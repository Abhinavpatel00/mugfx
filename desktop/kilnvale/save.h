#ifndef KILNVALE_SAVE_H
#define KILNVALE_SAVE_H

/* Versioned chunked save/load over mu_lib/mu/mu_save.h (§3.9).
 * Stores only named creatures + trust states so individual bonds stay compact.
 * Registers an explicit upgrade callback table from day one.
 */

#include "app.h"
#include "../../mu_lib/mu/mu_macros.h"
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_SAVE_FORMAT_ID   0x4B564C31u /* "KVL1" */
#define KV_SAVE_BUF_CAP     16384u

enum KvSaveChunkId {
    KV_CHUNK_META    = 0x4D455441u, /* "META" */
    KV_CHUNK_PLAYER  = 0x504C5952u, /* "PLYR" */
    KV_CHUNK_WORLD   = 0x57524C44u, /* "WRLD" */
    KV_CHUNK_NAMED   = 0x4E414D44u, /* "NAMD" */
    KV_CHUNK_QUEST   = 0x51555354u, /* "QBST" */
    KV_CHUNK_PEDIA   = 0x50454449u, /* "PEDI" */
    KV_CHUNK_WEATHER = 0x57544852u  /* "WTHR" */
};

uint32_t save_app_to_buf(const KvApp *app, uint8_t *buf, uint32_t cap_bytes);
bool     load_app_from_buf(KvApp *app, const uint8_t *buf, uint32_t size_bytes);

MU_END_EXTERN_C

#endif
