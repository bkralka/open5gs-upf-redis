#ifndef UPF_REDIS_SNAPSHOT_H
#define UPF_REDIS_SNAPSHOT_H

#include "context.h"

void upf_redis_snapshot(upf_sess_t *sess);
void upf_redis_forget(upf_sess_t *sess);

bool lab_enabled(void);
void lab_clear(void);
ogs_pkbuf_t *lab_copy_body(ogs_pfcp_message_t *m);
void lab_save(upf_sess_t *s, ogs_pkbuf_t *mod);
void lab_load(void);
#endif
