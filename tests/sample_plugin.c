#include "lhiew/plugin.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SAMPLE_PLUGIN_NO_SYMBOL

LHIEW_PLUGIN_EXPORT int lhiew_sample_dummy_symbol(void);

int lhiew_sample_dummy_symbol(void) {
    return 42;
}

#else

static uint32_t fnv1a_range(const lhiewPluginHost *host, size_t start, size_t len, int *ok) {
    uint32_t hash = UINT32_C(2166136261);
    uint8_t buf[256];
    size_t pos = start;
    size_t remaining = len;
    *ok = 1;
    while (remaining > 0) {
        size_t chunk = remaining < sizeof(buf) ? remaining : sizeof(buf);
        if (!host->read_bytes(pos, buf, chunk)) {
            *ok = 0;
            return 0;
        }
        for (size_t i = 0; i < chunk; ++i) {
            hash ^= buf[i];
            hash *= UINT32_C(16777619);
        }
        pos += chunk;
        remaining -= chunk;
    }
    return hash;
}

static int sample_run(const lhiewPluginHost *host) {
    if (!host || !host->read_bytes || !host->stage_patch ||
        !host->set_status || !host->goto_offset)
        return LHIEW_PLUGIN_ERROR;

    const char *action = getenv("LHIEW_SAMPLE_PLUGIN_ACTION");
    if (!action || !action[0] || strcmp(action, "checksum") == 0) {
        size_t start = host->block_active ? host->block_start : 0;
        size_t len = host->block_active
            ? (host->block_end - host->block_start + 1)
            : host->file_size;
        int ok = 0;
        uint32_t hash = fnv1a_range(host, start, len, &ok);
        if (!ok) {
            host->set_status("Checksum read failed");
            return LHIEW_PLUGIN_ERROR;
        }
        char msg[128];
        snprintf(msg, sizeof(msg), "FNV1a=0x%08" PRIx32 " (%zu bytes)", hash, len);
        host->set_status(msg);
        return LHIEW_PLUGIN_OK;
    }

    if (strcmp(action, "patch") == 0) {
        if (host->cur_byte >= host->file_size) {
            host->set_status("Nothing to patch at EOF");
            return LHIEW_PLUGIN_ERROR;
        }
        size_t avail = host->file_size - host->cur_byte;
        size_t count = avail >= 2 ? 2 : 1;
        uint8_t bytes[2] = {0, 0};
        if (!host->read_bytes(host->cur_byte, bytes, count)) {
            host->set_status("Patch read failed");
            return LHIEW_PLUGIN_ERROR;
        }
        for (size_t i = 0; i < count; ++i)
            bytes[i] = (uint8_t)(bytes[i] ^ 0xffu);
        if (!host->stage_patch(host->cur_byte, bytes, count)) {
            host->set_status("Stage patch failed");
            return LHIEW_PLUGIN_ERROR;
        }
        (void)host->goto_offset(host->cur_byte + count);
        char msg[128];
        snprintf(msg, sizeof(msg), "Patched %zu bytes at 0x%zx", count, host->cur_byte);
        host->set_status(msg);
        return LHIEW_PLUGIN_OK;
    }

    if (strcmp(action, "goto") == 0) {
        size_t target = host->file_size >= 8 ? 8 : (host->file_size ? host->file_size - 1 : 0);
        if (!host->goto_offset(target)) {
            host->set_status("Goto failed");
            return LHIEW_PLUGIN_ERROR;
        }
        char msg[128];
        snprintf(msg, sizeof(msg), "Moved to 0x%zx", target);
        host->set_status(msg);
        return LHIEW_PLUGIN_OK;
    }

    if (strcmp(action, "reload") == 0) {
        if (!host->filename || !host->filename[0]) {
            host->set_status("No filename for reload");
            return LHIEW_PLUGIN_ERROR;
        }
        FILE *fp = fopen(host->filename, "ab");
        if (!fp) {
            host->set_status("Cannot open file for append");
            return LHIEW_PLUGIN_ERROR;
        }
        static const uint8_t trailer[4] = {'R', 'L', 'D', '!'};
        size_t wrote = fwrite(trailer, 1, sizeof(trailer), fp);
        int closed = fclose(fp);
        if (wrote != sizeof(trailer) || closed != 0) {
            host->set_status("External write failed");
            return LHIEW_PLUGIN_ERROR;
        }
        host->set_status("Appended RLD! on disk");
        return LHIEW_PLUGIN_RELOAD;
    }

    if (strcmp(action, "inspect") == 0) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "sz=%zu cur=0x%zx va=0x%" PRIx64 " blk=%d:%zu..%zu mask=0x%" PRIx32,
                 host->file_size, host->cur_byte, host->local_address,
                 host->block_active, host->block_start, host->block_end,
                 host->file_mask);
        host->set_status(msg);
        return LHIEW_PLUGIN_OK;
    }

    if (strcmp(action, "error") == 0) {
        host->set_status("Simulated plugin failure");
        return LHIEW_PLUGIN_ERROR;
    }

    host->set_status("Unknown sample action");
    return LHIEW_PLUGIN_ERROR;
}

static const lhiewPluginInfo plugin_descriptor = {
#ifdef SAMPLE_PLUGIN_BAD_ABI
    .abi_version = LHIEW_PLUGIN_ABI_VERSION + 99u,
    .name = "Bad ABI Plugin",
    .description = "Intentional ABI mismatch test module",
    .file_mask = LHIEW_PLUGIN_MASK_ALL,
#elif defined(SAMPLE_PLUGIN_ELF_ONLY)
    .abi_version = LHIEW_PLUGIN_ABI_VERSION,
    .name = "ELF Inspector",
    .description = "Inspect ELF binaries only",
    .file_mask = LHIEW_PLUGIN_MASK_ELF,
#else
    .abi_version = LHIEW_PLUGIN_ABI_VERSION,
    .name = "Sample Plugin",
    .description = "Checksum, patch, goto, and reload module",
    .file_mask = LHIEW_PLUGIN_MASK_ALL,
#endif
    .run = sample_run,
};

const lhiewPluginInfo *lhiew_plugin_info(void) {
    return &plugin_descriptor;
}

#endif
