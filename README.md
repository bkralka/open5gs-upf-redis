# Open5GS UPF z zapisem reguł sesji w bazie Redis

Zmodyfikowana funkcja UPF z projektu [Open5GS](https://github.com/open5gs/open5gs) 2.8.0. Kod powstał w ramach pracy inżynierskiej "Wdrożenie 5G Core w środowisku cloud-native wraz ze szczegółową analizą interfejsu N4/PFCP" (AGH, 2026) i odpowiada wariantowi KMGR opisanemu w pracy.

## Działanie

1. Po zestawieniu sesji UPF zapisuje w bazie Redis treść dwóch żądań PFCP: Session Establishment i Session Modification.
2. Po uruchomieniu nowa instancja UPF odczytuje ten zapis i instaluje reguły tymczasowe, bez czekania na SMF.
3. Gdy SMF ponownie prześle reguły, UPF zastępuje nimi reguły tymczasowe.

Do czasu zastąpienia reguł UPF nie wysyła raportów Session Report.

## Zawartość

- `open5gs-2.8.0-upf-redis.patch` - wszystkie zmiany względem Open5GS 2.8.0 (commit 157f611)
- `src/upf/` - te same zmienione i dodane pliki w całości
- `Dockerfile` - budowanie zmodyfikowanej funkcji UPF

Najważniejsza część znajduje się w pliku `src/upf/redis-snapshot.c`. Funkcja `lab_save` zapisuje żądania, a `lab_load` odczytuje je i instaluje reguły.

## Budowanie

    git clone --depth 1 --branch v2.8.0 https://github.com/open5gs/open5gs.git
    cd open5gs
    git apply ../open5gs-2.8.0-upf-redis.patch
    meson setup build --buildtype=release
    ninja -C build src/upf/open5gs-upfd

Oprócz zależności Open5GS potrzebna jest biblioteka hiredis (pakiet `libhiredis-dev`). Przy nowszych wersjach programu CMake należy ustawić zmienną `CMAKE_POLICY_VERSION_MINIMUM=3.5`.

## Zmienne środowiskowe

- `UPF_REDIS_HOST` - adres bazy Redis (port 6379). Bez tej zmiennej UPF nie korzysta z bazy.
- `UPF_LAB_TRIAL` - oznaczenie próby, część klucza w bazie. Bez tej zmiennej reguły nie są zapisywane ani odtwarzane.
- `UPF_LAB_MODE` - `restore` włącza instalację reguł z bazy, `control` tylko odczytuje zapis i czeka na reguły od SMF.

## Ograniczenia

Kod jest prototypem badawczym i nie nadaje się do użycia produkcyjnego.

- Obsługuje jedną sesję PDU typu IPv4.
- Zapis w bazie wygasa po 60 s.
- Połączenie z bazą Redis nie jest szyfrowane ani uwierzytelniane.
- UPF zapisuje dodatkowo tekstowy podgląd reguł do celów diagnostycznych. Nie służy on do ich odtwarzania i nie wygasa.

## Licencja

Kod jest oparty na projekcie Open5GS (autor: Sukchan Lee i współtwórcy). Zmiany w funkcji UPF wprowadził Bartosz Kralka w listopadzie 2026 r. Całość jest dostępna na licencji GNU AGPL v3 lub nowszej (plik LICENSE), tak jak Open5GS
