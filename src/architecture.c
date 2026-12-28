#include "lhiew/types.h"
#include "lhiew/architecture.h"
#include "lhiew/archive.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/render.h"

#include <ctype.h>
#include <string.h>

#define PROFILE(id, label, arch, endian) {id, label, {arch, MODE_LONG_COMPAT_32, endian}}

static const architectureProfile profiles[] = {
    PROFILE("auto", "Auto (file header)", ARCH_UNKNOWN, 0),
    {"x86-real16", "x86 real 16", {ARCH_X86, REAL, 0}},
    {"x86-16", "x86 16", {ARCH_X86, MODE_LONG_COMPAT_16, 0}},
    {"x86-32", "x86 32", {ARCH_X86, MODE_LONG_COMPAT_32, 0}},
    {"x86-64", "x86 64", {ARCH_X86, MODE_LONG_COMPAT_64, 0}},
    PROFILE("arm-le", "ARM LE", ARCH_ARM, 0),
    PROFILE("arm-be", "ARM BE", ARCH_ARM, 1),
    PROFILE("thumb-le", "Thumb LE", ARCH_THUMB, 0),
    PROFILE("thumb-be", "Thumb BE", ARCH_THUMB, 1),
    PROFILE("aarch64", "AArch64", ARCH_AARCH64, 0),
    PROFILE("riscv32", "RISC-V32 + C", ARCH_RISCV32, 0),
    PROFILE("riscv64", "RISC-V64 + C", ARCH_RISCV64, 0),
    PROFILE("mips32-le", "MIPS32 LE", ARCH_MIPS32, 0),
    PROFILE("mips32-be", "MIPS32 BE", ARCH_MIPS32, 1),
    PROFILE("mips64-le", "MIPS64 LE", ARCH_MIPS64, 0),
    PROFILE("mips64-be", "MIPS64 BE", ARCH_MIPS64, 1),
    PROFILE("ppc32-le", "PowerPC32 LE", ARCH_PPC32, 0),
    PROFILE("ppc32-be", "PowerPC32 BE", ARCH_PPC32, 1),
    PROFILE("ppc64-le", "PowerPC64 LE", ARCH_PPC64, 0),
    PROFILE("ppc64-be", "PowerPC64 BE", ARCH_PPC64, 1),
    PROFILE("sparc32", "SPARC32 BE", ARCH_SPARC32, 1),
    PROFILE("sparc64", "SPARC V9 BE", ARCH_SPARC64, 1),
    PROFILE("systemz", "SystemZ BE", ARCH_SYSTEMZ, 1),
    PROFILE("m68k", "M68K 68040", ARCH_M68K, 1),
    PROFILE("ebpf-le", "eBPF LE", ARCH_EBPF, 0),
    PROFILE("ebpf-be", "eBPF BE", ARCH_EBPF, 1),
    PROFILE("sh4-le", "SuperH SH4 LE", ARCH_SH, 0),
    PROFILE("sh4-be", "SuperH SH4 BE", ARCH_SH, 1),
    PROFILE("tricore", "TriCore 1.6.2", ARCH_TRICORE, 0),
    PROFILE("xcore", "XCore", ARCH_XCORE, 0),
    PROFILE("tms320c64x", "TMS320C64x", ARCH_TMS320C64X, 0),
    PROFILE("m6809", "Motorola 6809", ARCH_M680X, 1),
    PROFILE("mos6502", "MOS 6502", ARCH_MOS65XX, 0),
};

static binaryInfo detected;
static const FILE *detected_file;
static size_t detected_size;
static int detected_prefer_mz;

size_t architecture_profile_count(void) {
    return sizeof(profiles) / sizeof(profiles[0]);
}

const architectureProfile *architecture_profile(size_t index) {
    return index < architecture_profile_count() ? &profiles[index] : NULL;
}

int architecture_find(const char *id, size_t *index) {
    for (size_t i = 0; i < architecture_profile_count(); ++i) {
        const char *known = profiles[i].id;
        size_t at = 0;
        while (known[at] && known[at] == (id[at] == '_' ? '-' : tolower((unsigned char)id[at])))
            at++;
        if (!known[at] && !id[at]) {
            *index = i;
            return 1;
        }
    }
    return 0;
}

const binaryInfo *architecture_binary_info(void) {
    return global_cfg.binary_detected && detected_file == global_cfg.fp &&
           detected_size == global_cfg.num_bytes &&
           detected_prefer_mz == global_cfg.prefer_mz_header ? &detected : NULL;
}

static void apply_spec(architectureSpec spec) {
    global_cfg.architecture = spec.id;
    global_cfg.disassembler_mode = spec.x86_mode;
    global_cfg.big_endian = spec.big_endian;
    global_cfg.disasm_sync_active = 0;
    if (global_cfg.disassembler_buffer) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
    }
}

void architecture_detect_file(void) {
    byteSource file = file_source();
    if (global_cfg.macho_slice_selected) {
        if (!binary_detect_slice(&file, global_cfg.macho_slice, &detected)) {
            global_cfg.macho_slice_selected = 0;
            global_cfg.macho_slice = 0;
            binary_detect(&file, &detected);
        }
    } else {
        binary_detect(&file, &detected);
    }
    detected_file = global_cfg.fp;
    detected_size = global_cfg.num_bytes;
    detected_prefer_mz = global_cfg.prefer_mz_header;
    global_cfg.binary_detected = 1;
    global_cfg.architecture_manual = 0;
    global_cfg.architecture_menu = 0;
    global_cfg.architecture_choice = 0;
    if (detected.status == BINARY_RAW) {
        /* Raw files retain the existing x86 mode until explicitly overridden. */
        architectureSpec raw = {ARCH_X86, global_cfg.disassembler_mode, 0};
        apply_spec(raw);
    } else if (detected.status == BINARY_DETECTED) {
        apply_spec(detected.architecture);
    } else {
        architectureSpec unknown = {ARCH_UNKNOWN, MODE_LONG_COMPAT_32, 0};
        apply_spec(unknown);
    }
}

int architecture_select_slice(size_t index) {
    byteSource file = file_source();
    binaryInfo next;
    if (!binary_detect_slice(&file, index, &next)) {
        if (next.slice_count > 0 && index >= next.slice_count)
            editor_set_status_message("Slice %zu out of range (0..%zu)",
                                      index, next.slice_count - 1);
        else if (next.format == BINARY_FORMAT_MACHO_FAT || next.format == BINARY_FORMAT_MACHO)
            editor_set_status_message("Malformed universal Mach-O slice %zu", index);
        else
            editor_set_status_message("Not a universal Mach-O binary");
        return 0;
    }
    detected = next;
    detected_file = global_cfg.fp;
    detected_size = global_cfg.num_bytes;
    global_cfg.binary_detected = 1;
    global_cfg.macho_slice = index;
    global_cfg.macho_slice_selected = 1;
    global_cfg.architecture_manual = 0;
    global_cfg.architecture_menu = 0;
    global_cfg.architecture_choice = 0;
    if (detected.status == BINARY_DETECTED) {
        apply_spec(detected.architecture);
    } else {
        architectureSpec unknown = {ARCH_UNKNOWN, MODE_LONG_COMPAT_32, 0};
        apply_spec(unknown);
    }
    executable_symbols_refresh();
    editor_set_status_message("Slice %zu/%zu: %s",
                              index, detected.slice_count, architecture_current_name());
    return 1;
}

static size_t matching_profile(void) {
    for (size_t index = 1; index < architecture_profile_count(); ++index) {
        const architectureSpec *spec = &profiles[index].spec;
        if (spec->id == global_cfg.architecture &&
            spec->big_endian == global_cfg.big_endian &&
            (spec->id != ARCH_X86 || spec->x86_mode == global_cfg.disassembler_mode))
            return index;
    }
    return 0;
}

size_t architecture_current_profile(void) {
    return global_cfg.architecture_manual ? matching_profile() : 0;
}

const architectureProfile *architecture_active_profile(void) {
    size_t index = matching_profile();
    return index ? &profiles[index] : NULL;
}

const char *architecture_spec_id(architectureSpec spec) {
    for (size_t index = 1; index < architecture_profile_count(); ++index) {
        const architectureSpec *p = &profiles[index].spec;
        if (p->id == spec.id &&
            p->big_endian == spec.big_endian &&
            (p->id != ARCH_X86 || p->x86_mode == spec.x86_mode))
            return profiles[index].id;
    }
    return "unsupported";
}

const char *architecture_current_name(void) {
    const architectureProfile *profile = architecture_active_profile();
    return profile ? profile->name : "Unsupported";
}

const char *architecture_detection_label(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info || info->status == BINARY_RAW)
        return "Raw (choose architecture)";
    if (info->status == BINARY_MALFORMED)
        return "Malformed header";
    if (info->status == BINARY_UNSUPPORTED) {
        if (info->format == BINARY_FORMAT_MACHO_FAT)
            return binary_format_name(info->format);
        return "Unsupported header/CPU";
    }
    if (info->status == BINARY_ARCHIVE)
        return info->archive;
    if (info->subtype && info->subtype[0])
        return info->subtype;
    return binary_info_format_label(info);
}

const char *architecture_selection_label(void) {
    if (global_cfg.architecture_manual)
        return "manual";
    const binaryInfo *info = architecture_binary_info();
    return !info || info->status == BINARY_RAW ? "auto/raw" : "auto";
}

int architecture_report_archive(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info || info->status != BINARY_ARCHIVE || global_cfg.architecture_manual)
        return 0;
    editor_set_status_message(ARCHIVE_NOTICE, info->archive);
    return 1;
}

void architecture_select(size_t index) {
    const architectureProfile *profile = architecture_profile(index);
    if (!profile)
        return;
    if (!index) {
        /* Re-detect even if a raw file was previously forced to another CPU. */
        global_cfg.disassembler_mode = global_cfg.default_x86_mode;
        architecture_detect_file();
    } else {
        apply_spec(profile->spec);
        global_cfg.architecture_manual = 1;
    }
    editor_set_status_message("%s: %s (%s)", index ? "Manual" : "Auto",
                              architecture_current_name(), architecture_detection_label());
}

int architecture_toggle_mz_header(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info) {
        architecture_detect_file();
        info = architecture_binary_info();
    }
    if (!info || !info->is_dual_header) {
        editor_set_status_message("Not a dual-header MZ executable");
        return 0;
    }
    global_cfg.prefer_mz_header = !global_cfg.prefer_mz_header;
    architecture_detect_file();
    executable_fixups_refresh();
    executable_symbols_refresh();
    editor_set_status_message("Active header: %s (%s)",
                              architecture_detection_label(),
                              architecture_current_name());
    return 1;
}

int architecture_jump_to_entry(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info || !info->has_entry || info->entry_offset >= global_cfg.num_bytes)
        return 0;
    global_cfg.cur_byte = info->entry_offset;
    switch_mode();
    return 1;
}

int architecture_region(size_t offset, binaryRegion *region) {
    const binaryInfo *info = architecture_binary_info();
    byteSource file = file_source();
    return info && (info->status == BINARY_DETECTED ||
                    (info->status == BINARY_UNSUPPORTED && global_cfg.architecture_manual)) &&
           binary_region_at(&file, info, offset, region);
}

int architecture_enum_regions(int (*visit)(const binaryRegion *region, void *ctx),
                              void *ctx) {
    const binaryInfo *info = architecture_binary_info();
    byteSource file = file_source();
    return info && (info->status == BINARY_DETECTED ||
                    (info->status == BINARY_UNSUPPORTED && global_cfg.architecture_manual)) &&
           binary_enum_regions(&file, info, visit, ctx);
}

int architecture_address_to_offset(uint64_t address, size_t *offset) {
    if (!offset || !global_cfg.num_bytes)
        return 0;
    const binaryInfo *info = architecture_binary_info();
    if (info && (info->status == BINARY_DETECTED ||
                 (info->status == BINARY_UNSUPPORTED && global_cfg.architecture_manual))) {
        byteSource file = file_source();
        return binary_offset_for_address(&file, info, address, offset);
    }
    if (address >= global_cfg.num_bytes)
        return 0;
    *offset = (size_t)address;
    return 1;
}

int architecture_is_object_file(void) {
    const binaryInfo *info = architecture_binary_info();
    return info && info->format == BINARY_FORMAT_ELF && !info->table_count;
}

int architecture_address_to_offset_near(uint64_t address, size_t from, size_t *offset) {
    binaryRegion region;
    if (offset && architecture_region(from, &region)) {
        if (address >= region.address && address - region.address < region.size) {
            *offset = region.offset + (size_t)(address - region.address);
            return 1;
        }
        if (architecture_is_object_file())
            return 0;
    }
    return architecture_address_to_offset(address, offset);
}

size_t architecture_alignment(void) {
    switch (global_cfg.architecture) {
        case ARCH_ARM: case ARCH_AARCH64: case ARCH_MIPS32: case ARCH_MIPS64:
        case ARCH_PPC32: case ARCH_PPC64: case ARCH_SPARC32: case ARCH_SPARC64:
        case ARCH_TMS320C64X:
            return 4;
        case ARCH_THUMB: case ARCH_SYSTEMZ: case ARCH_M68K: case ARCH_RISCV32:
        case ARCH_RISCV64: case ARCH_SH: case ARCH_TRICORE: case ARCH_XCORE:
            return 2;
        case ARCH_EBPF:
            return 8;
        default:
            return 1;
    }
}
