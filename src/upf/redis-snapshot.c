#define _GNU_SOURCE
#include <arpa/inet.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <hiredis/hiredis.h>

#include "redis-snapshot.h"

static redisContext *connect_to_redis(void)
{
    const char *host = getenv("UPF_REDIS_HOST");
    struct timeval timeout = { .tv_sec = 0, .tv_usec = 100000 };
    redisContext *conn;

    if (!host || !*host)
        return NULL;

    conn = redisConnectWithTimeout(host, 6379, timeout);
    if (!conn || conn->err || redisSetTimeout(conn, timeout) != REDIS_OK) {
        ogs_warn("UPF Redis lab: connection failed");
        if (conn)
            redisFree(conn);
        return NULL;
    }
    return conn;
}

static bool session_key(char *key, size_t size, const upf_sess_t *sess)
{
    const ogs_ip_t *ip = &sess->smf_n4_f_seid.ip;
    const char *pod = getenv("HOSTNAME");
    char ipv4[INET_ADDRSTRLEN] = "-";
    char ipv6[INET6_ADDRSTRLEN] = "-";
    int written;

    if ((!ip->ipv4 && !ip->ipv6) ||
        (ip->ipv4 && !inet_ntop(AF_INET, &ip->addr, ipv4, sizeof(ipv4))) ||
        (ip->ipv6 && !inet_ntop(AF_INET6, ip->addr6, ipv6, sizeof(ipv6)))) {
        ogs_warn("UPF Redis lab: missing or invalid SMF F-SEID address");
        return false;
    }

    written = snprintf(key, size, "upf-lab:%s:v2:%s|%s|%" PRIu64,
            pod ? pod : "upf", ipv4, ipv6, sess->smf_n4_f_seid.seid);
    return written > 0 && (size_t)written < size;
}

void upf_redis_snapshot(upf_sess_t *sess)
{
    redisContext *conn;
    redisReply *reply;
    ogs_pfcp_pdr_t *pdr;
    ogs_pfcp_far_t *far;
    char key[256];
    char ue_ip[INET_ADDRSTRLEN] = "";
    char *snapshot = NULL;
    size_t length = 0;
    FILE *stream;

    if (!session_key(key, sizeof(key), sess))
        return;
    conn = connect_to_redis();
    if (!conn)
        return;
    stream = open_memstream(&snapshot, &length);
    if (!stream) {
        ogs_warn("UPF Redis lab: snapshot allocation failed");
        redisFree(conn);
        return;
    }
    if (sess->ipv4)
        inet_ntop(AF_INET, sess->ipv4->addr, ue_ip, sizeof(ue_ip));
    fprintf(stream, "format=upf-lab-v2 ue_ipv4=%s upf_seid=%" PRIu64
            " smf_seid=%" PRIu64 "\n", ue_ip, sess->upf_n4_seid,
            sess->smf_n4_f_seid.seid);
    ogs_list_for_each(&sess->pfcp.pdr_list, pdr) {
        fprintf(stream, "pdr id=%u precedence=%u src_if=%u far=%u"
                " has_f_teid=%u n3_teid=%u\n", (unsigned)pdr->id,
                (unsigned)pdr->precedence, (unsigned)pdr->src_if,
                pdr->far ? (unsigned)pdr->far->id : 0,
                (unsigned)(pdr->f_teid_len > 0),
                pdr->f_teid_len ? (unsigned)pdr->f_teid.teid : 0);
    }
    ogs_list_for_each(&sess->pfcp.far_list, far) {
        fprintf(stream, "far id=%u action=%u dst_if=%u"
                " has_outer_header=%u outer_teid=%u\n", (unsigned)far->id,
                (unsigned)far->apply_action, (unsigned)far->dst_if,
                (unsigned)(far->outer_header_creation_len > 0),
                far->outer_header_creation_len ?
                    (unsigned)far->outer_header_creation.teid : 0);
    }
    if (fclose(stream) != 0) {
        free(snapshot);
        redisFree(conn);
        ogs_warn("UPF Redis lab: snapshot formatting failed");
        return;
    }
    reply = redisCommand(conn, "SET %s %b", key, snapshot, length);
    if (!reply || reply->type != REDIS_REPLY_STATUS)
        ogs_warn("UPF Redis lab: snapshot write failed");
    else
        ogs_info("UPF Redis lab: saved %s", key);
    if (reply)
        freeReplyObject(reply);
    free(snapshot);
    redisFree(conn);
}

void upf_redis_forget(upf_sess_t *sess)
{
    redisContext *conn;
    redisReply *reply;
    char key[256];

    if (!session_key(key, sizeof(key), sess))
        return;
    conn = connect_to_redis();
    if (!conn)
        return;
    reply = redisCommand(conn, "DEL %s", key);
    if (!reply || reply->type != REDIS_REPLY_INTEGER)
        ogs_warn("UPF Redis lab: snapshot deletion failed");
    if (reply)
        freeReplyObject(reply);
    redisFree(conn);
}
#include "n4-handler.h"

/* Lab scope: one IPv4 PDU session, one Establishment followed by a FAR-only
 * Modification. Redis lives in a trusted, isolated lab namespace. Each trial
 * supplies its own key and the snapshot expires after 60 seconds. */
bool lab_enabled(void)
{
    const char *run = getenv("UPF_LAB_TRIAL");
    return run && *run && strlen(run) <= 64;
}

static void trial_key(char *key, size_t n)
{
    snprintf(key, n, "upf-lab:%s:pilot3:%s", getenv("HOSTNAME"), getenv("UPF_LAB_TRIAL"));
}

void lab_clear(void)
{
    char key[192];
    trial_key(key, sizeof(key));
    redisContext *c = connect_to_redis();
    if (!c) return;
    redisReply *r = redisCommand(c, "DEL %s", key);
    if (r) freeReplyObject(r);
    redisFree(c);
}

/* The encoder converts scalar IEs in place. Preserve the live message. */
ogs_pkbuf_t *lab_copy_body(ogs_pfcp_message_t *message)
{
    ogs_pfcp_message_t *copy = ogs_malloc(sizeof(*copy));
    if (!copy) return NULL;
    memcpy(copy, message, sizeof(*copy));
    ogs_pkbuf_t *body = ogs_pfcp_build_msg(copy);
    ogs_free(copy);
    return body;
}

static bool far_update_only(const uint8_t *p, size_t n)
{
    if (!n) return false;
    while (n >= 4) {
        size_t len = (p[2] << 8) | p[3];
        if (((p[0] << 8) | p[1]) != OGS_PFCP_UPDATE_FAR_TYPE || len > n-4)
            return false;
        p += 4 + len;
        n -= 4 + len;
    }
    return n == 0;
}

static ogs_pfcp_message_t *parse_body(ogs_pkbuf_t *body, bool initial)
{
    ogs_pfcp_message_t *m = ogs_calloc(1, sizeof(*m));
    if (!m) return NULL;
    int rv;
    if (initial) {
        m->h.type = OGS_PFCP_SESSION_ESTABLISHMENT_REQUEST_TYPE;
        rv = ogs_tlv_parse_msg(&m->pfcp_session_establishment_request,
                &ogs_pfcp_msg_desc_pfcp_session_establishment_request, body, OGS_TLV_MODE_T2_L2);
    } else {
        m->h.type = OGS_PFCP_SESSION_MODIFICATION_REQUEST_TYPE;
        rv = ogs_tlv_parse_msg(&m->pfcp_session_modification_request,
                &ogs_pfcp_msg_desc_pfcp_session_modification_request, body, OGS_TLV_MODE_T2_L2);
    }
    if (rv == OGS_OK) return m;
    ogs_free(m);
    return NULL;
}

void lab_save(upf_sess_t *s, ogs_pkbuf_t *mod)
{
    ogs_pkbuf_t *first = s->lab_initial;
    s->lab_initial = NULL; /* A second modification is outside this experiment. */
    if (!first) return;
    ogs_pfcp_message_t *m = NULL;
    ogs_pkbuf_t *resolved = NULL;
    if (ogs_list_count(&upf_self()->sess_list) != 1 || !s->ipv4 || s->ipv6 ||
            !far_update_only(mod->data, mod->len)) goto done;
    m = parse_body(first, true);
    if (!m) goto done;
    ogs_pfcp_session_establishment_request_t *req = &m->pfcp_session_establishment_request;
    if (!req->pdn_type.presence || req->pdn_type.u8 != OGS_PDU_SESSION_TYPE_IPV4)
        goto done;
    ogs_pfcp_f_teid_t assigned[OGS_MAX_NUM_OF_PDR];
    bool have_ue_ip = false;
    for (size_t i = 0; i < OGS_ARRAY_SIZE(req->create_pdr); i++) {
        ogs_pfcp_tlv_create_pdr_t *create = &req->create_pdr[i];
        if (!create->presence) break;
        if (create->pdi.ue_ip_address.presence) {
            ogs_pfcp_ue_ip_addr_t *ip = create->pdi.ue_ip_address.data;
            if (ip && ip->ipv4 && ip->addr == s->ipv4->addr[0]) have_ue_ip = true;
        }
        if (!create->pdi.local_f_teid.presence) continue;
        if (i >= OGS_ARRAY_SIZE(assigned)) goto done;
        ogs_pfcp_pdr_t *p = ogs_pfcp_pdr_find(&s->pfcp, create->pdr_id.u16);
        if (!p || p->f_teid.ch || !p->f_teid.ipv4 || !p->f_teid.teid ||
                p->f_teid_len != 9) goto done;
        assigned[i] = p->f_teid;
        assigned[i].teid = htobe32(p->f_teid.teid);
        create->pdi.local_f_teid.data = &assigned[i];
        create->pdi.local_f_teid.len = p->f_teid_len;
    }
    if (!have_ue_ip) goto done;
    req->pfcpsereq_flags.presence = 1;
    ogs_pfcp_sereq_flags_t flags = { .value = req->pfcpsereq_flags.u8 };
    flags.restoration_indication = 1;
    req->pfcpsereq_flags.u8 = flags.value;
    resolved = ogs_pfcp_build_msg(m);
    if (!resolved || resolved->len > 8192 || mod->len > 8192) goto done;
    /* Store both bodies in a single atomic SET, with their framing. */
    size_t len = 2 + resolved->len + mod->len;
    uint8_t *buf = ogs_malloc(len);
    if (!buf) goto done;
    buf[0] = resolved->len >> 8;
    buf[1] = resolved->len & 255;
    memcpy(buf+2, resolved->data, resolved->len);
    memcpy(buf+2+resolved->len, mod->data, mod->len);
    char key[192];
    trial_key(key, sizeof(key));
    redisContext *c = connect_to_redis();
    if (c) {
        redisReply *r = redisCommand(c, "SET %s %b EX 60", key, buf, len);
        if (r && r->type == REDIS_REPLY_STATUS)
            ogs_info("LAB_SAVED key=%s smf_seid=%" PRIu64, key, s->smf_n4_f_seid.seid);
        if (r) freeReplyObject(r);
        redisFree(c);
    }
    ogs_free(buf);
done:
    if (!resolved) ogs_warn("LAB: no eligible one-session forwarding snapshot");
    if (resolved) ogs_pkbuf_free(resolved);
    if (m) ogs_free(m);
    ogs_pkbuf_free(first);
}

void lab_load(void)
{
    if (!lab_enabled()) return;
    char key[192];
    trial_key(key, sizeof(key));
    redisContext *c = connect_to_redis();
    if (!c) return;
    redisReply *r = redisCommand(c, "GETDEL %s", key);
    redisFree(c);
    if (!r) return;
    ogs_pkbuf_t *a = NULL, *b = NULL;
    ogs_pfcp_message_t *ma = NULL, *mb = NULL;
    if (r->type != REDIS_REPLY_STRING || r->len <= 2 || r->len > 16386) goto done;
    const uint8_t *p = (uint8_t *)r->str;
    size_t n = (p[0]<<8) | p[1];
    if (!n || n > 8192 || n >= r->len-2 || r->len-2-n > 8192 ||
            !far_update_only(p+2+n, r->len-2-n)) goto done;
    const char *mode = getenv("UPF_LAB_MODE");
    ogs_info("PAIR_READY key=%s mode=%s", key, mode ? mode : "unset");
    if (!mode || strcmp(mode, "restore") != 0) goto done;
    a = ogs_pkbuf_alloc(NULL, n);
    b = ogs_pkbuf_alloc(NULL, r->len-2-n);
    if (!a || !b) goto done;
    ogs_pkbuf_put_data(a, p+2, n);
    ogs_pkbuf_put_data(b, p+2+n, r->len-2-n);
    ma = parse_body(a, true);
    mb = parse_body(b, false);
    if (!ma || !mb || !ogs_list_empty(&upf_self()->sess_list)) goto done;
    upf_sess_t *s = upf_sess_add_by_message(ma);
    if (!s) goto done;
    s->lab_provisional = true;
    if (upf_n4_handle_session_establishment_request(s, NULL, &ma->pfcp_session_establishment_request) &&
        upf_n4_handle_session_modification_request(s, NULL, &mb->pfcp_session_modification_request)) {
        ogs_info("LAB_APPLIED key=%s smf_seid=%" PRIu64 " pdr=%d far=%d", key,
                s->smf_n4_f_seid.seid, ogs_list_count(&s->pfcp.pdr_list),
                ogs_list_count(&s->pfcp.far_list));
    } else {
        ogs_error("LAB: local install failed; discarding temporary session");
        upf_sess_remove(s);
    }
done:
    if (ma) ogs_free(ma);
    if (mb) ogs_free(mb);
    if (a) ogs_pkbuf_free(a);
    if (b) ogs_pkbuf_free(b);
    freeReplyObject(r);
}

