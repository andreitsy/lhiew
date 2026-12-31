#include "lhiew/types.h"
#include "lhiew/disassembler.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/names.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "byte_reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "Zydis/Zydis.h"
#include <capstone/capstone.h>

#define DISASSEMBLY_LOOKBACK 128
#define MAX_INSTRUCTION_BYTES 24

typedef struct instructionDecoder {
    ZydisDecoder zydis;
    ZydisFormatter formatter;
    csh capstone;
    cs_insn *instruction;
    const binaryInfo *info;
    size_t alignment;
    int enabled;
    int follow_pointers;         /* Find where branches through memory go. */
} instructionDecoder;

static int decoder_init(instructionDecoder *decoder) {
    memset(decoder, 0, sizeof(*decoder));
    decoder->info = architecture_binary_info();
    decoder->alignment = architecture_alignment();
    if (global_cfg.architecture == ARCH_UNKNOWN)
        return 1;
    if (global_cfg.architecture == ARCH_X86) {
        static const ZydisMachineMode modes[] = {
            ZYDIS_MACHINE_MODE_REAL_16, ZYDIS_MACHINE_MODE_LONG_COMPAT_16,
            ZYDIS_MACHINE_MODE_LONG_COMPAT_32, ZYDIS_MACHINE_MODE_LONG_64
        };
        static const ZydisStackWidth widths[] = {
            ZYDIS_STACK_WIDTH_16, ZYDIS_STACK_WIDTH_16,
            ZYDIS_STACK_WIDTH_32, ZYDIS_STACK_WIDTH_64
        };
        if ((unsigned)global_cfg.disassembler_mode >= sizeof(modes) / sizeof(modes[0]))
            return 0;
        ZydisFormatterStyle style = global_cfg.intel_syntax
            ? ZYDIS_FORMATTER_STYLE_INTEL
            : ZYDIS_FORMATTER_STYLE_ATT;
        if (!ZYAN_SUCCESS(ZydisDecoderInit(&decoder->zydis,
                         modes[global_cfg.disassembler_mode], widths[global_cfg.disassembler_mode])) ||
            !ZYAN_SUCCESS(ZydisFormatterInit(&decoder->formatter, style)))
            return 0;
    } else {
        cs_arch arch;
        cs_mode mode = global_cfg.big_endian ? CS_MODE_BIG_ENDIAN : CS_MODE_LITTLE_ENDIAN;
        switch (global_cfg.architecture) {
            case ARCH_ARM: arch = CS_ARCH_ARM; mode |= CS_MODE_ARM; break;
            case ARCH_THUMB: arch = CS_ARCH_ARM; mode |= CS_MODE_THUMB; break;
            case ARCH_AARCH64: arch = CS_ARCH_ARM64; mode = CS_MODE_LITTLE_ENDIAN; break;
            case ARCH_MIPS32: arch = CS_ARCH_MIPS; mode |= CS_MODE_MIPS32; break;
            case ARCH_MIPS64: arch = CS_ARCH_MIPS; mode |= CS_MODE_MIPS64; break;
            case ARCH_PPC32: arch = CS_ARCH_PPC; mode |= CS_MODE_32; break;
            case ARCH_PPC64: arch = CS_ARCH_PPC; mode |= CS_MODE_64; break;
            case ARCH_SPARC32: arch = CS_ARCH_SPARC; break;
            case ARCH_SPARC64: arch = CS_ARCH_SPARC; mode |= CS_MODE_V9; break;
            case ARCH_SYSTEMZ: arch = CS_ARCH_SYSZ; break;
            case ARCH_M68K: arch = CS_ARCH_M68K; mode |= CS_MODE_M68K_040; break;
            case ARCH_RISCV32: arch = CS_ARCH_RISCV; mode |= CS_MODE_RISCV32 | CS_MODE_RISCVC; break;
            case ARCH_RISCV64: arch = CS_ARCH_RISCV; mode |= CS_MODE_RISCV64 | CS_MODE_RISCVC; break;
            case ARCH_EBPF: arch = CS_ARCH_BPF; mode |= CS_MODE_BPF_EXTENDED; break;
            case ARCH_SH: arch = CS_ARCH_SH; mode |= CS_MODE_SH4 | CS_MODE_SHFPU; break;
            case ARCH_TRICORE: arch = CS_ARCH_TRICORE; mode |= CS_MODE_TRICORE_162; break;
            case ARCH_XCORE: arch = CS_ARCH_XCORE; break;
            case ARCH_TMS320C64X: arch = CS_ARCH_TMS320C64X; break;
            case ARCH_M680X: arch = CS_ARCH_M680X; mode = CS_MODE_M680X_6809; break;
            case ARCH_MOS65XX: arch = CS_ARCH_MOS65XX; mode = CS_MODE_MOS65XX_6502; break;
            default: return 0;
        }
        if (cs_open(arch, mode, &decoder->capstone) != CS_ERR_OK)
            return 0;
        if (global_cfg.architecture == ARCH_ARM || global_cfg.architecture == ARCH_THUMB ||
            global_cfg.architecture == ARCH_AARCH64 || global_cfg.architecture == ARCH_RISCV32 ||
            global_cfg.architecture == ARCH_RISCV64) {
            (void)cs_option(decoder->capstone, CS_OPT_DETAIL, CS_OPT_ON);
        }
        decoder->instruction = cs_malloc(decoder->capstone);
        if (!decoder->instruction) {
            cs_close(&decoder->capstone);
            return 0;
        }
    }
    decoder->enabled = 1;
    return 1;
}

static void decoder_free(instructionDecoder *decoder) {
    if (decoder->instruction)
        cs_free(decoder->instruction, 1);
    if (decoder->capstone)
        cs_close(&decoder->capstone);
}

static size_t count_packed_run(size_t offset, size_t limit_len, uint8_t target) {
    uint8_t chunk[256];
    size_t count = 0;
    while (count < limit_len) {
        size_t want = limit_len - count;
        if (want > sizeof(chunk))
            want = sizeof(chunk);
        if (!file_read(offset + count, chunk, want))
            break;
        size_t i = 0;
        while (i < want && chunk[i] == target)
            ++i;
        count += i;
        if (i < want)
            break;
    }
    return count;
}

static int resolve_disasm_target(uint64_t target_addr, size_t from, size_t *target_offset) {
    uint64_t unbased = global_cfg.has_rebase
        ? target_addr - (uint64_t)global_cfg.rebase_delta : target_addr;
    return architecture_address_to_offset_near(unbased, from, target_offset);
}

/* Whether the linker has yet to fill in the operand of an instruction. In an object file, a
   relocated operand refers to nothing. If some relocations could not be read, most operands
   in memory have one, but few direct branches do. */
static int is_placeholder(const binaryInfo *info, size_t start, size_t length, int is_branch) {
    const char *name;
    if (!info || !info->is_object)
        return 0;
    int relocated = executable_relocation_name(start, start + length, &name);
    return relocated > 0 || (relocated < 0 && !is_branch);
}

/* Note where a direct branch of this length goes. */
static void set_branch(const binaryInfo *info, disassemblerRow *row, size_t length,
                       uint64_t address, int is_call) {
    row->has_branch_addr = 1;
    row->branch_is_call = is_call;
    if (is_placeholder(info, row->start_byte, length, 1))
        return;
    row->branch_target_addr = address;
    row->has_branch_target = resolve_disasm_target(address, row->start_byte, &row->branch_target);
}

/* Whether the pointer at an address is the one that a running program would use. The linker
   has yet to fill in those of an object file, and the loader those of a NetWare module and
   the import slots, which hold the RVA of a name until then. */
static int pointer_is_final(const binaryInfo *info, uint64_t address) {
    if (!address)
        return 0;                       /* A placeholder in an unknown kind of object file. */
    if (architecture_is_object_file() ||
        (info && (info->is_object || info->format == BINARY_FORMAT_NLM)))
        return 0;
    if (global_cfg.has_rebase)
        address -= (uint64_t)global_cfg.rebase_delta;
    return !executable_is_import_slot(address);
}

/* Give a branch through memory the target that the pointer there holds, if it maps into
   the file. */
static void follow_pointer(const binaryInfo *info, disassemblerRow *row, size_t size) {
    uint8_t bytes[8];
    byteSource file = file_source_optional();
    if ((size != 4 && size != 8) || row->mem_target_offset == SIZE_MAX ||
        !source_read(&file, row->mem_target_offset, bytes, size))
        return;
    uint64_t stored = size == 8 ? read_le64(bytes) : read_le32(bytes);
    if (!stored)
        return;
    uint64_t address = addressing_stored_to_local(stored);
    size_t target;
    if (!resolve_disasm_target(address, row->start_byte, &target) ||
        !pointer_is_final(info, row->mem_target_addr))
        return;
    row->has_branch_target = 1;
    row->has_branch_addr = 1;
    row->branch_is_indirect = 1;
    row->branch_is_call = row->mem_is_call;
    row->branch_target = target;
    row->branch_target_addr = address;
}

static void extract_capstone_branch(const instructionDecoder *decoder, disassemblerRow *row) {
    const cs_insn *insn = decoder->instruction;
    if (!insn || !insn->detail)
        return;
    int is_call = cs_insn_group(decoder->capstone, insn, CS_GRP_CALL) != 0;
    if (!is_call &&
        !cs_insn_group(decoder->capstone, insn, CS_GRP_JUMP) &&
        !cs_insn_group(decoder->capstone, insn, CS_GRP_BRANCH_RELATIVE))
        return;

    int found = 0;
    uint64_t target_addr = 0;
    if (global_cfg.architecture == ARCH_ARM || global_cfg.architecture == ARCH_THUMB) {
        const cs_arm *arm = &insn->detail->arm;
        for (uint8_t i = 0; i < arm->op_count; ++i) {
            if (arm->operands[i].type == ARM_OP_IMM) {
                target_addr = (uint32_t)arm->operands[i].imm;
                found = 1;
            }
        }
        if (found && global_cfg.architecture == ARCH_THUMB)
            target_addr &= ~(uint64_t)1;
    } else if (global_cfg.architecture == ARCH_AARCH64) {
        const cs_arm64 *arm64 = &insn->detail->arm64;
        for (uint8_t i = 0; i < arm64->op_count; ++i) {
            if (arm64->operands[i].type == ARM64_OP_IMM) {
                target_addr = (uint64_t)arm64->operands[i].imm;
                found = 1;
            }
        }
    } else if (global_cfg.architecture == ARCH_RISCV32 ||
               global_cfg.architecture == ARCH_RISCV64) {
        if (insn->id == RISCV_INS_JALR || insn->id == RISCV_INS_C_JR ||
            insn->id == RISCV_INS_C_JALR)
            return;
        const cs_riscv *riscv = &insn->detail->riscv;
        if (insn->id == RISCV_INS_C_JAL ||
            (insn->id == RISCV_INS_JAL && riscv->op_count >= 2 &&
             riscv->operands[0].type == RISCV_OP_REG &&
             riscv->operands[0].reg != RISCV_REG_X0))
            is_call = 1;
        for (uint8_t i = 0; i < riscv->op_count; ++i) {
            if (riscv->operands[i].type == RISCV_OP_IMM) {
                target_addr = row->address + (uint64_t)riscv->operands[i].imm;
                if (global_cfg.architecture == ARCH_RISCV32)
                    target_addr &= UINT32_MAX;
                found = 1;
            }
        }
    }

    if (found)
        set_branch(decoder->info, row, insn->size, target_addr, is_call);
}

typedef struct vxdNameEntry {
    uint16_t id;
    const char *name;
} vxdNameEntry;

typedef struct vxdServiceEntry {
    uint16_t vxd_id;
    uint16_t service_id;
    const char *name;
} vxdServiceEntry;

static const vxdNameEntry vxd_names[] = {
    {0x0001, "VMM"},
    {0x0002, "DEBUG"},
    {0x0003, "VPICD"},
    {0x0004, "VDMAD"},
    {0x0005, "VTD"},
    {0x0006, "V86MMGR"},
    {0x0007, "PAGESWAP"},
    {0x0008, "PARITY"},
    {0x0009, "REBOOT"},
    {0x000A, "VDD"},
    {0x000B, "VSD"},
    {0x000C, "VMD"},
    {0x000D, "VKD"},
    {0x000E, "VCD"},
    {0x000F, "VPD"},
    {0x0010, "IOS"},
    {0x0011, "VMCPD"},
    {0x0012, "EBIOS"},
    {0x0014, "VNETBIOS"},
    {0x0015, "DOSMGR"},
    {0x0017, "SHELL"},
    {0x0018, "VMPoll"},
    {0x0021, "PAGEFILE"},
    {0x0027, "VXDLDR"},
    {0x0028, "NDIS"},
    {0x002A, "VWIN32"},
    {0x002B, "VCOMM"},
    {0x0032, "VCOND"},
    {0x0033, "CONFIGMG"},
    {0x0036, "VFBACKUP"},
    {0x0037, "VMINI"},
    {0x003E, "VNETSUP"},
    {0x0040, "IFSMgr"},
};

static const vxdServiceEntry vxd_services[] = {
    /* VMM (0x0001) */
    {0x0001, 0x0000, "Get_VMM_Version"},
    {0x0001, 0x0001, "Get_Cur_VM_Handle"},
    {0x0001, 0x0002, "Test_Cur_VM_Handle"},
    {0x0001, 0x0003, "Get_Sys_VM_Handle"},
    {0x0001, 0x0004, "Test_Sys_VM_Handle"},
    {0x0001, 0x0005, "Validate_VM_Handle"},
    {0x0001, 0x0006, "Get_VMM_Reenter_Count"},
    {0x0001, 0x0007, "Begin_Reentrant_Execution"},
    {0x0001, 0x0008, "End_Reentrant_Execution"},
    {0x0001, 0x0009, "Install_V86_Break_Point"},
    {0x0001, 0x000A, "Remove_V86_Break_Point"},
    {0x0001, 0x000B, "Allocate_V86_Call_Back"},
    {0x0001, 0x000C, "Allocate_PM_Call_Back"},
    {0x0001, 0x000D, "Call_When_VM_Returns"},
    {0x0001, 0x000E, "Schedule_Global_Event"},
    {0x0001, 0x000F, "Schedule_VM_Event"},
    {0x0001, 0x0010, "Call_Global_Event"},
    {0x0001, 0x0011, "Call_VM_Event"},
    {0x0001, 0x0012, "Cancel_Global_Event"},
    {0x0001, 0x0013, "Cancel_VM_Event"},
    {0x0001, 0x001A, "Enable_VM_Ints"},
    {0x0001, 0x001B, "Disable_VM_Ints"},
    {0x0001, 0x001C, "Map_Flat"},
    {0x0001, 0x001D, "Map_Lin_To_VM_Addr"},
    {0x0001, 0x0041, "Hook_V86_Int_Chain"},
    {0x0001, 0x0042, "Get_V86_Int_Vector"},
    {0x0001, 0x0043, "Set_V86_Int_Vector"},
    {0x0001, 0x0044, "Get_PM_Int_Vector"},
    {0x0001, 0x0045, "Set_PM_Int_Vector"},
    {0x0001, 0x0046, "Simulate_Int"},
    {0x0001, 0x0047, "Simulate_Iret"},
    {0x0001, 0x0048, "Simulate_Far_Call"},
    {0x0001, 0x0049, "Simulate_Far_Jmp"},
    {0x0001, 0x004A, "Simulate_Far_Ret"},
    {0x0001, 0x004F, "_HeapAllocate"},
    {0x0001, 0x0050, "_HeapReAllocate"},
    {0x0001, 0x0051, "_HeapFree"},
    {0x0001, 0x0052, "_HeapGetSize"},
    {0x0001, 0x0053, "_PageAllocate"},
    {0x0001, 0x0054, "_PageReAllocate"},
    {0x0001, 0x0055, "_PageFree"},
    {0x0001, 0x0056, "_PageLock"},
    {0x0001, 0x0057, "_PageUnLock"},
    {0x0001, 0x0058, "_PageGetSizeAddr"},
    {0x0001, 0x0059, "_PageGetAllocInfo"},
    {0x0001, 0x005A, "_GetFreePageCount"},
    {0x0001, 0x0063, "_LinPageLock"},
    {0x0001, 0x0064, "_LinPageUnLock"},
    {0x0001, 0x006C, "_MapPhysToLinear"},
    {0x0001, 0x0071, "Hook_V86_Page"},
    {0x0001, 0x0076, "_Allocate_GDT_Selector"},
    {0x0001, 0x0077, "_Free_GDT_Selector"},
    {0x0001, 0x0078, "_Allocate_LDT_Selector"},
    {0x0001, 0x0079, "_Free_LDT_Selector"},
    {0x0001, 0x008F, "Hook_Device_Service"},
    {0x0001, 0x0090, "Hook_Device_V86_API"},
    {0x0001, 0x0091, "Hook_Device_PM_API"},
    {0x0001, 0x0096, "Install_IO_Handler"},
    {0x0001, 0x0097, "Enable_Global_Trapping"},
    {0x0001, 0x0098, "Enable_Local_Trapping"},
    {0x0001, 0x0099, "Disable_Global_Trapping"},
    {0x0001, 0x009A, "Disable_Local_Trapping"},
    {0x0001, 0x009E, "Get_System_Time"},
    {0x0001, 0x00A1, "Set_Global_Time_Out"},
    {0x0001, 0x00A2, "Set_VM_Time_Out"},
    {0x0001, 0x00A3, "Cancel_Time_Out"},
    {0x0001, 0x00B4, "Create_Semaphore"},
    {0x0001, 0x00B5, "Destroy_Semaphore"},
    {0x0001, 0x00B6, "Wait_Semaphore"},
    {0x0001, 0x00B7, "Signal_Semaphore"},
    {0x0001, 0x00DF, "Out_Debug_String"},
    {0x0001, 0x00E0, "Out_Debug_Chr"},
    {0x0001, 0x00E1, "In_Debug_Chr"},
    {0x0001, 0x00E6, "Get_DDB"},
    /* VDD (0x000A) */
    {0x000A, 0x0000, "Get_Version"},
    {0x000A, 0x0001, "PIF_State"},
    {0x000A, 0x0002, "Get_GrabRtn"},
    {0x000A, 0x0003, "Hide_Cursor"},
    {0x000A, 0x0004, "Set_VMType"},
    {0x000A, 0x0005, "Get_ModTime"},
    {0x000A, 0x0006, "Set_HCurTrk"},
    {0x000A, 0x0007, "Msg_ClrScrn"},
    {0x000A, 0x0008, "Msg_ForColor"},
    {0x000A, 0x0009, "Msg_BakColor"},
    {0x000A, 0x000A, "Msg_TextOut"},
    {0x000A, 0x000B, "Msg_SetCursPos"},
    /* VMD (0x000C) */
    {0x000C, 0x0000, "Get_Version"},
    {0x000C, 0x0001, "Set_Mouse_Type"},
    {0x000C, 0x0002, "Get_Mouse_Owner"},
    {0x000C, 0x0003, "Post_Pointer_Message"},
    {0x000C, 0x0004, "Set_Cursor_Proc"},
    {0x000C, 0x0005, "Call_Cursor_Proc"},
    /* VKD (0x000D) */
    {0x000D, 0x0000, "Get_Version"},
    {0x000D, 0x0001, "Define_Hot_Key"},
    {0x000D, 0x0002, "Remove_Hot_Key"},
    {0x000D, 0x0003, "Local_Enable_Hot_Key"},
    {0x000D, 0x0004, "Local_Disable_Hot_Key"},
    {0x000D, 0x0005, "Reflect_Hot_Key"},
    {0x000D, 0x0006, "Cancel_Hot_Key_State"},
    {0x000D, 0x0007, "Force_Keys"},
    {0x000D, 0x0008, "Get_Kbd_Owner"},
    {0x000D, 0x0009, "Define_Paste_Mode"},
    {0x000D, 0x000A, "Start_Paste"},
    {0x000D, 0x000B, "Cancel_Paste"},
    {0x000D, 0x000C, "Get_Msg_Key"},
    /* IOS (0x0010) */
    {0x0010, 0x0000, "Get_Version"},
    {0x0010, 0x0001, "BD_Register_Device"},
    {0x0010, 0x0002, "Find_Int13_Drive"},
    {0x0010, 0x0003, "Get_Device_List"},
    {0x0010, 0x0004, "SendCommand"},
    {0x0010, 0x0005, "BD_Command_Complete"},
    {0x0010, 0x0006, "Synchronous_Command"},
    {0x0010, 0x0007, "Register"},
    {0x0010, 0x0008, "Requestor_Service"},
    {0x0010, 0x0009, "Exclusive_Access"},
    /* SHELL (0x0017) */
    {0x0017, 0x0000, "Get_Version"},
    {0x0017, 0x0001, "Resolve_Contention"},
    {0x0017, 0x0002, "Event"},
    {0x0017, 0x0003, "SYSMODAL_Message"},
    {0x0017, 0x0004, "Message"},
    /* VWIN32 (0x002A) */
    {0x002A, 0x0000, "Get_Version"},
    {0x002A, 0x0001, "DIOCCompletionRoutine"},
    {0x002A, 0x0002, "_VWIN32_QueueUserApc"},
    {0x002A, 0x0010, "Int21Dispatch"},
    {0x002A, 0x0029, "Int31Dispatch"},
    /* IFSMgr (0x0040) */
    {0x0040, 0x0000, "Get_Version"},
    {0x0040, 0x0001, "RegisterMount"},
    {0x0040, 0x0002, "RegisterNet"},
    {0x0040, 0x0003, "RegisterMailSlot"},
    {0x0040, 0x0004, "Attach"},
    {0x0040, 0x0005, "Detach"},
    {0x0040, 0x0006, "Get_NetTime"},
    {0x0040, 0x0007, "Get_DOSTime"},
    {0x0040, 0x0008, "SetupConnection"},
    {0x0040, 0x0009, "DerefConnection"},
    {0x0040, 0x000A, "ServerDOSCall"},
    {0x0040, 0x000B, "CompleteAsync"},
    {0x0040, 0x000C, "RegisterHeap"},
    {0x0040, 0x000D, "GetHeap"},
    {0x0040, 0x000E, "RetHeap"},
    {0x0040, 0x000F, "CheckHeap"},
    {0x0040, 0x0012, "Block"},
    {0x0040, 0x0013, "Wakeup"},
    {0x0040, 0x0014, "Yield"},
    {0x0040, 0x0015, "SchedEvent"},
    {0x0040, 0x0016, "QueueEvent"},
    {0x0040, 0x0017, "KillEvent"},
    {0x0040, 0x0018, "FreeIOReq"},
    {0x0040, 0x0032, "Ring0_FileIO"},
    {0x0040, 0x0067, "InstallFileSystemApiHook"},
    {0x0040, 0x0068, "RemoveFileSystemApiHook"},
};

#define VMM_MAX_FILE_BYTES (2u * 1024u * 1024u)
#define VMM_NAME_MAX       63u

typedef struct vmmCustomVxd {
    uint16_t id;
    char     name[VMM_NAME_MAX + 1];
} vmmCustomVxd;

typedef struct vmmCustomService {
    uint16_t vxd_id;
    uint16_t service_id;
    char     name[VMM_NAME_MAX + 1];
} vmmCustomService;

typedef struct vmmTable {
    vmmCustomVxd     *vxds;
    size_t            vxd_count;
    size_t            vxd_cap;
    vmmCustomService *services;
    size_t            service_count;
    size_t            service_cap;
} vmmTable;

typedef struct vmmToken {
    const char *ptr;
    size_t      len;
} vmmToken;

static vmmTable custom_vmm;
static int vmm_atexit_registered;

static void vmm_table_free(vmmTable *table) {
    if (!table)
        return;
    free(table->vxds);
    free(table->services);
    *table = (vmmTable){0};
}

static void vmm_register_cleanup(void) {
    if (!vmm_atexit_registered) {
        atexit(disassembler_reset_vmm);
        vmm_atexit_registered = 1;
    }
}

static int vmm_valid_name(const char *s, size_t len) {
    if (!s || len < 1 || len > VMM_NAME_MAX)
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 33u || c > 126u)
            return 0;
    }
    return 1;
}

static int vmm_parse_hex16(const char *s, size_t len, uint16_t *out) {
    if (!s || !len)
        return 0;
    int has_prefix = 0;
    if (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        len -= 2;
        has_prefix = 1;
    }
    if (!has_prefix && len >= 1 && (s[len - 1] == 'h' || s[len - 1] == 'H'))
        len--;
    if (len < 1 || len > 4)
        return 0;
    uint32_t value = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        uint32_t digit;
        if (c >= '0' && c <= '9')
            digit = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = (uint32_t)(c - 'A' + 10);
        else
            return 0;
        value = (value << 4) | digit;
    }
    *out = (uint16_t)value;
    return 1;
}

static int vmm_append_vxd(vmmTable *table, uint16_t id, const char *name, size_t len) {
    if (!id || !vmm_valid_name(name, len))
        return 0;
    if (table->vxd_count == table->vxd_cap) {
        size_t next = table->vxd_cap ? table->vxd_cap * 2 : 16;
        if (next < table->vxd_cap || next > SIZE_MAX / sizeof(*table->vxds))
            return 0;
        vmmCustomVxd *grown = realloc(table->vxds, next * sizeof(*grown));
        if (!grown)
            return 0;
        table->vxds = grown;
        table->vxd_cap = next;
    }
    vmmCustomVxd *entry = &table->vxds[table->vxd_count++];
    entry->id = id;
    memcpy(entry->name, name, len);
    entry->name[len] = '\0';
    return 1;
}

static int vmm_append_service(vmmTable *table, uint16_t vxd_id, uint16_t service_id,
                              const char *name, size_t len) {
    if (!vxd_id || service_id > 0x7FFFu || !vmm_valid_name(name, len))
        return 0;
    if (table->service_count == table->service_cap) {
        size_t next = table->service_cap ? table->service_cap * 2 : 32;
        if (next < table->service_cap || next > SIZE_MAX / sizeof(*table->services))
            return 0;
        vmmCustomService *grown = realloc(table->services, next * sizeof(*grown));
        if (!grown)
            return 0;
        table->services = grown;
        table->service_cap = next;
    }
    vmmCustomService *entry = &table->services[table->service_count++];
    entry->vxd_id = vxd_id;
    entry->service_id = service_id;
    memcpy(entry->name, name, len);
    entry->name[len] = '\0';
    return 1;
}

static int vmm_find_vxd_id_by_name(const vmmTable *table, const char *name, size_t len,
                                   uint16_t *out_id) {
    if (!vmm_valid_name(name, len))
        return 0;
    for (size_t i = table->vxd_count; i > 0; --i) {
        const vmmCustomVxd *entry = &table->vxds[i - 1];
        if (strlen(entry->name) == len && strncasecmp(entry->name, name, len) == 0) {
            *out_id = entry->id;
            return 1;
        }
    }
    for (size_t i = 0; i < sizeof(vxd_names) / sizeof(vxd_names[0]); ++i) {
        if (strlen(vxd_names[i].name) == len && strncasecmp(vxd_names[i].name, name, len) == 0) {
            *out_id = vxd_names[i].id;
            return 1;
        }
    }
    return 0;
}

static int vmm_resolve_vxd_ref(const vmmTable *table, const char *s, size_t len,
                               uint16_t *out_id) {
    if (vmm_find_vxd_id_by_name(table, s, len, out_id))
        return 1;
    uint16_t parsed = 0;
    if (vmm_parse_hex16(s, len, &parsed) && parsed != 0) {
        *out_id = parsed;
        return 1;
    }
    return 0;
}

static void vmm_trim_span(const char **ptr, size_t *len) {
    const char *s = *ptr;
    size_t n = *len;
    while (n > 0 && (s[0] == ' ' || s[0] == '\t')) {
        s++;
        n--;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    *ptr = s;
    *len = n;
}

static size_t vmm_split_tokens(const char *s, size_t len, vmmToken *tokens, size_t max_tokens) {
    size_t count = 0;
    size_t pos = 0;
    while (pos < len) {
        while (pos < len && (s[pos] == ' ' || s[pos] == '\t'))
            pos++;
        if (pos >= len)
            break;
        size_t start = pos;
        while (pos < len && s[pos] != ' ' && s[pos] != '\t')
            pos++;
        if (count < max_tokens) {
            tokens[count].ptr = s + start;
            tokens[count].len = pos - start;
        }
        count++;
        if (count > max_tokens)
            break;
    }
    return count;
}

static int vmm_parse_section_header(vmmTable *table, const char *s, size_t len,
                                    uint16_t *current_vxd_id, int *seen_section) {
    if (len < 3 || s[0] != '[' || s[len - 1] != ']')
        return 0;
    const char *inner = s + 1;
    size_t inner_len = len - 2;
    vmm_trim_span(&inner, &inner_len);
    if (!inner_len)
        return 0;

    const char *colon = memchr(inner, ':', inner_len);
    if (colon) {
        const char *left = inner;
        size_t left_len = (size_t)(colon - inner);
        const char *right = colon + 1;
        size_t right_len = inner_len - left_len - 1;
        vmm_trim_span(&left, &left_len);
        vmm_trim_span(&right, &right_len);
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(left, left_len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, right, right_len))
            return 0;
        *current_vxd_id = vxd_id;
        *seen_section = 1;
        return 1;
    }

    vmmToken tokens[3];
    size_t ntok = vmm_split_tokens(inner, inner_len, tokens, 2);
    if (ntok == 1) {
        uint16_t vxd_id = 0;
        if (!vmm_resolve_vxd_ref(table, tokens[0].ptr, tokens[0].len, &vxd_id))
            return 0;
        *current_vxd_id = vxd_id;
        *seen_section = 1;
        return 1;
    }
    if (ntok == 2) {
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(tokens[0].ptr, tokens[0].len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, tokens[1].ptr, tokens[1].len))
            return 0;
        *current_vxd_id = vxd_id;
        *seen_section = 1;
        return 1;
    }
    return 0;
}

static int vmm_parse_line(vmmTable *table, const char *line, size_t line_len,
                          uint16_t *current_vxd_id, int *seen_section) {
    int indented = line_len > 0 && (line[0] == ' ' || line[0] == '\t');
    for (size_t i = 0; i < line_len; ++i) {
        if (line[i] == ';' || line[i] == '#') {
            line_len = i;
            break;
        }
    }
    const char *s = line;
    size_t len = line_len;
    vmm_trim_span(&s, &len);
    if (!len)
        return 1;

    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c != '\t' && (c < 32u || c > 126u))
            return 0;
    }

    if (s[0] == '[')
        return vmm_parse_section_header(table, s, len, current_vxd_id, seen_section);

    vmmToken tokens[4];
    size_t ntok = vmm_split_tokens(s, len, tokens, 3);
    if (ntok == 0 || ntok > 3)
        return 0;

    if (ntok == 1) {
        const char *eq = memchr(tokens[0].ptr, '=', tokens[0].len);
        if (!eq)
            return 0;
        size_t left_len = (size_t)(eq - tokens[0].ptr);
        const char *right = eq + 1;
        size_t right_len = tokens[0].len - left_len - 1;
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(tokens[0].ptr, left_len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, right, right_len))
            return 0;
        *current_vxd_id = vxd_id;
        return 1;
    }

    if (ntok == 2) {
        vmmToken t0 = tokens[0];
        vmmToken t1 = tokens[1];
        if (t0.len > 1 && (t0.ptr[t0.len - 1] == '=' || t0.ptr[t0.len - 1] == ':')) {
            uint16_t vxd_id = 0;
            if (!vmm_parse_hex16(t0.ptr, t0.len - 1, &vxd_id) || !vxd_id ||
                !vmm_append_vxd(table, vxd_id, t1.ptr, t1.len))
                return 0;
            *current_vxd_id = vxd_id;
            return 1;
        }
        if (t1.len > 1 && t1.ptr[0] == '=') {
            uint16_t vxd_id = 0;
            if (!vmm_parse_hex16(t0.ptr, t0.len, &vxd_id) || !vxd_id ||
                !vmm_append_vxd(table, vxd_id, t1.ptr + 1, t1.len - 1))
                return 0;
            *current_vxd_id = vxd_id;
            return 1;
        }
        const char *dot = memchr(t0.ptr, '.', t0.len);
        if (dot) {
            size_t left_len = (size_t)(dot - t0.ptr);
            const char *right = dot + 1;
            size_t right_len = t0.len - left_len - 1;
            uint16_t vxd_id = 0, svc_id = 0;
            if (!vmm_resolve_vxd_ref(table, t0.ptr, left_len, &vxd_id) ||
                !vmm_parse_hex16(right, right_len, &svc_id) || svc_id > 0x7FFFu)
                return 0;
            return vmm_append_service(table, vxd_id, svc_id, t1.ptr, t1.len);
        }
        const char *colon = memchr(t0.ptr, ':', t0.len);
        if (colon) {
            size_t left_len = (size_t)(colon - t0.ptr);
            const char *right = colon + 1;
            size_t right_len = t0.len - left_len - 1;
            uint16_t vxd_id = 0, svc_id = 0;
            if (!vmm_parse_hex16(t0.ptr, left_len, &vxd_id) || !vxd_id ||
                !vmm_parse_hex16(right, right_len, &svc_id) || svc_id > 0x7FFFu)
                return 0;
            return vmm_append_service(table, vxd_id, svc_id, t1.ptr, t1.len);
        }
        if (indented || *seen_section) {
            uint16_t svc_id = 0;
            if (!*current_vxd_id || !vmm_parse_hex16(t0.ptr, t0.len, &svc_id) ||
                svc_id > 0x7FFFu)
                return 0;
            return vmm_append_service(table, *current_vxd_id, svc_id, t1.ptr, t1.len);
        }
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(t0.ptr, t0.len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, t1.ptr, t1.len))
            return 0;
        *current_vxd_id = vxd_id;
        return 1;
    }

    /* ntok == 3 */
    vmmToken t0 = tokens[0];
    vmmToken t1 = tokens[1];
    vmmToken t2 = tokens[2];
    if (t0.len == 3 && strncasecmp(t0.ptr, "VxD", 3) == 0) {
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(t1.ptr, t1.len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, t2.ptr, t2.len))
            return 0;
        *current_vxd_id = vxd_id;
        return 1;
    }
    if (t1.len == 1 && (t1.ptr[0] == '=' || t1.ptr[0] == ':')) {
        uint16_t vxd_id = 0;
        if (!vmm_parse_hex16(t0.ptr, t0.len, &vxd_id) || !vxd_id ||
            !vmm_append_vxd(table, vxd_id, t2.ptr, t2.len))
            return 0;
        *current_vxd_id = vxd_id;
        return 1;
    }
    uint16_t vxd_id = 0, svc_id = 0;
    if (!vmm_parse_hex16(t0.ptr, t0.len, &vxd_id) || !vxd_id ||
        !vmm_parse_hex16(t1.ptr, t1.len, &svc_id) || svc_id > 0x7FFFu)
        return 0;
    return vmm_append_service(table, vxd_id, svc_id, t2.ptr, t2.len);
}

int disassembler_load_vmm_bytes(const char *data, size_t size) {
    if (!data || size > VMM_MAX_FILE_BYTES)
        return 0;
    if (size > 0 && memchr(data, '\0', size) != NULL)
        return 0;

    vmmTable parsed = {0};
    uint16_t current_vxd_id = 0;
    int seen_section = 0;
    size_t pos = 0;
    while (pos < size) {
        size_t line_start = pos;
        while (pos < size && data[pos] != '\n')
            pos++;
        size_t line_len = pos - line_start;
        if (pos < size && data[pos] == '\n')
            pos++;
        if (line_len > 0 && data[line_start + line_len - 1] == '\r')
            line_len--;
        if (!vmm_parse_line(&parsed, data + line_start, line_len,
                            &current_vxd_id, &seen_section)) {
            vmm_table_free(&parsed);
            return 0;
        }
    }

    vmm_table_free(&custom_vmm);
    custom_vmm = parsed;
    vmm_register_cleanup();
    disassembler_clear_cache();
    return 1;
}

int disassembler_load_vmm_file(const char *path) {
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;

    char *buf = malloc(VMM_MAX_FILE_BYTES + 1);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    size_t nread = fread(buf, 1, VMM_MAX_FILE_BYTES + 1, fp);
    int io_err = ferror(fp);
    fclose(fp);

    if (io_err || nread > VMM_MAX_FILE_BYTES) {
        free(buf);
        return 0;
    }
    int ok = disassembler_load_vmm_bytes(buf, nread);
    free(buf);
    return ok;
}

void disassembler_reset_vmm(void) {
    vmm_table_free(&custom_vmm);
    disassembler_clear_cache();
}

static const char *lookup_vxd_name(uint16_t vxd_id) {
    for (size_t i = custom_vmm.vxd_count; i > 0; --i)
        if (custom_vmm.vxds[i - 1].id == vxd_id)
            return custom_vmm.vxds[i - 1].name;
    for (size_t i = 0; i < sizeof(vxd_names) / sizeof(vxd_names[0]); ++i)
        if (vxd_names[i].id == vxd_id)
            return vxd_names[i].name;
    return NULL;
}

static const char *lookup_vxd_service(uint16_t vxd_id, uint16_t service_id) {
    for (size_t i = custom_vmm.service_count; i > 0; --i)
        if (custom_vmm.services[i - 1].vxd_id == vxd_id &&
            custom_vmm.services[i - 1].service_id == service_id)
            return custom_vmm.services[i - 1].name;
    for (size_t i = 0; i < sizeof(vxd_services) / sizeof(vxd_services[0]); ++i)
        if (vxd_services[i].vxd_id == vxd_id && vxd_services[i].service_id == service_id)
            return vxd_services[i].name;
    return NULL;
}

/* Windows 3.x/9x LE/LX VxD/VMM service call: int 20h followed by 32-bit
   (service_id | (vxd_id << 16)), bit 15 of service_id selects jmp vs call. */
static size_t decode_le_vxd_call(const uint8_t *code, size_t length, char *text) {
    if (length < 6 || code[0] != 0xCD || code[1] != 0x20)
        return 0;
    uint16_t service_raw = (uint16_t)((uint16_t)code[2] | ((uint16_t)code[3] << 8));
    uint16_t vxd_id = (uint16_t)((uint16_t)code[4] | ((uint16_t)code[5] << 8));
    if (!vxd_id)
        return 0;
    int is_jmp = (service_raw & 0x8000u) != 0;
    uint16_t service_id = (uint16_t)(service_raw & 0x7FFFu);
    if (vxd_id == 0x0001u) {
        const char *svc = lookup_vxd_service(vxd_id, service_id);
        if (svc)
            snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %s",
                     is_jmp ? "VMMjmp" : "VMMcall", svc);
        else
            snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %04Xh",
                     is_jmp ? "VMMjmp" : "VMMcall", (unsigned)service_id);
        return 6;
    }
    const char *vxd = lookup_vxd_name(vxd_id);
    const char *svc = lookup_vxd_service(vxd_id, service_id);
    if (vxd && svc)
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %s.%s",
                 is_jmp ? "VxDjmp" : "VxDcall", vxd, svc);
    else if (vxd)
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %s.%04Xh",
                 is_jmp ? "VxDjmp" : "VxDcall", vxd, (unsigned)service_id);
    else if (svc)
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %04Xh.%s",
                 is_jmp ? "VxDjmp" : "VxDcall", (unsigned)vxd_id, svc);
    else
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s %04Xh.%04Xh",
                 is_jmp ? "VxDjmp" : "VxDcall", (unsigned)vxd_id, (unsigned)service_id);
    return 6;
}

/* Zydis cuts a printed branch target to the address size, but a 67h prefix changes
   that size without changing the target. Print the target at the width of the code
   instead, or at 32 bits if a target in 16-bit code needs them.
   Addresses beyond 64 KiB in 16-bit code are linear, except in NE files, where the
   upper half is a segment number. The segment base is unknown, so take the target
   relative to the instruction instead of cutting it to 16 bits. */
static void set_branch_target_width(ZydisDecodedInstruction *instruction,
                                    const ZydisDecodedOperand *operand, uint64_t address,
                                    int segmented) {
    if (!segmented && instruction->stack_width == 16 && address > UINT16_MAX &&
        instruction->operand_width == 16 &&
        operand->type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand->imm.is_relative)
        instruction->operand_width = 32;
    ZyanU64 target;
    if (operand->type != ZYDIS_OPERAND_TYPE_IMMEDIATE || !operand->imm.is_relative ||
        !ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(instruction, operand, address, &target)))
        return;
    instruction->address_width = instruction->stack_width;
    if (instruction->stack_width == 16 && target > UINT16_MAX)
        instruction->address_width = 32;
}

static size_t decode_instruction(instructionDecoder *decoder, size_t offset,
                                 size_t anchor, disassemblerRow *row) {
    char *text = row->diss_str;
    row->has_branch_target = 0;
    row->has_branch_addr = 0;
    row->branch_is_indirect = 0;
    row->branch_is_call = 0;
    row->branch_target = 0;
    row->branch_target_addr = 0;
    row->has_mem_target = 0;
    row->mem_is_call = 0;
    row->mem_is_jump = 0;
    row->has_data_addr = 0;
    row->mem_target_addr = 0;
    row->mem_target_offset = SIZE_MAX;
    row->jump_key = '\0';
    size_t limit_len = global_cfg.num_bytes - offset;
    if (offset < anchor && anchor - offset < limit_len)
        limit_len = anchor - offset;
    const binaryInfo *info = decoder->info;
    if (info && info->has_entry && offset < info->entry_offset &&
        info->entry_offset - offset < limit_len)
        limit_len = info->entry_offset - offset;
    /* A section can start inside a broader mapped segment. Resolve each row
       so it gets the tighter boundary and its own runtime address. */
    binaryRegion region;
    uint64_t address = offset;
    if (architecture_region(offset, &region)) {
        size_t within = offset - region.offset;
        address = region.address + within;
        if (region.size - within < limit_len)
            limit_len = region.size - within;
    }
    if (global_cfg.has_rebase)
        address += (uint64_t)global_cfg.rebase_delta;
    row->address = address;
    size_t length = limit_len;
    uint8_t code[MAX_INSTRUCTION_BYTES];
    if (length > sizeof(code))
        length = sizeof(code);
    if (!file_read(offset, code, length) || !decoder->enabled || address % decoder->alignment)
        goto invalid;

    if (global_cfg.architecture == ARCH_X86) {
        if (info && (info->format == BINARY_FORMAT_LE || info->format == BINARY_FORMAT_LX)) {
            size_t vxd_len = decode_le_vxd_call(code, length, text);
            if (vxd_len)
                return vxd_len;
        }
        if ((global_cfg.pack_nops && code[0] == 0x90) ||
            (global_cfg.pack_int3 && code[0] == 0xCC)) {
            size_t run = count_packed_run(offset, limit_len, code[0]);
            if (run > 1) {
                snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s (x%zu)",
                         code[0] == 0x90 ? "nop" : "int3", run);
                return run;
            }
        }
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder->zydis, code,
                                                 length, &instruction, operands)))
            goto invalid;
        set_branch_target_width(&instruction, &operands[0], address,
                                info && info->format == BINARY_FORMAT_NE);
        if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(
                &decoder->formatter, &instruction, operands, instruction.operand_count_visible,
                text, DISASSEMBLED_BUFFER_SIZE, address, ZYAN_NULL)))
            goto invalid;
        if ((instruction.meta.category == ZYDIS_CATEGORY_CALL ||
             instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
             instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
            instruction.operand_count_visible > 0 &&
            operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
            operands[0].imm.is_relative) {
            ZyanU64 target_addr = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[0],
                                                      row->address, &target_addr))) {
                if (info && info->format == BINARY_FORMAT_NE &&
                    instruction.operand_width == 16 && target_addr <= 0xFFFFu) {
                    uint64_t unrebased_row = global_cfg.has_rebase
                        ? row->address - (uint64_t)global_cfg.rebase_delta : row->address;
                    uint64_t seg_high = unrebased_row & ~UINT64_C(0xFFFF);
                    if (seg_high) {
                        uint64_t seg_target = seg_high | (target_addr & 0xFFFFu);
                        target_addr = global_cfg.has_rebase
                            ? seg_target + (uint64_t)global_cfg.rebase_delta : seg_target;
                    }
                }
                set_branch(info, row, instruction.length, target_addr,
                           instruction.meta.category == ZYDIS_CATEGORY_CALL);
            }
        }
        int is_ctrl_xfer = instruction.meta.category == ZYDIS_CATEGORY_CALL ||
                           instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
                           instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR;
        for (ZyanU8 op_i = 0; op_i < instruction.operand_count_visible; ++op_i) {
            if (operands[op_i].type != ZYDIS_OPERAND_TYPE_MEMORY)
                continue;
            ZyanU64 mem_addr = 0;
            int has_addr = 0, has_place = 1;
            if (operands[op_i].mem.base == ZYDIS_REGISTER_RIP ||
                operands[op_i].mem.base == ZYDIS_REGISTER_EIP) {
                has_addr = ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operands[op_i],
                                                                 row->address, &mem_addr));
            } else if (instruction.stack_width != 16 &&
                       operands[op_i].mem.segment != ZYDIS_REGISTER_FS &&
                       operands[op_i].mem.segment != ZYDIS_REGISTER_GS &&
                       operands[op_i].mem.base == ZYDIS_REGISTER_NONE &&
                       operands[op_i].mem.index == ZYDIS_REGISTER_NONE &&
                       operands[op_i].mem.disp.size > 0) {
                /* Nothing says where FS, GS and the segments of 16-bit code start. */
                uint64_t raw = (uint64_t)operands[op_i].mem.disp.value;
                if (instruction.address_width == 16)
                    raw &= UINT16_MAX;
                else if (instruction.address_width == 32)
                    raw &= UINT32_MAX;
                mem_addr = addressing_stored_to_local(raw);
                has_addr = 1;
                /* Of the object files, only Mach-O ones have addresses for their sections. */
                has_place = !info || !info->is_object || info->format == BINARY_FORMAT_MACHO;
                if (!is_ctrl_xfer) {
                    /* Only for its name: a reference scan finds the address itself. */
                    if (has_place && !is_placeholder(info, offset, instruction.length, 0)) {
                        row->has_data_addr = 1;
                        row->mem_target_addr = mem_addr;
                    }
                    break;
                }
            }
            if (has_addr) {
                size_t mem_off = SIZE_MAX;
                row->mem_is_call = (instruction.meta.category == ZYDIS_CATEGORY_CALL);
                row->mem_is_jump = (instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
                                    instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR);
                if (!has_place || is_placeholder(info, offset, instruction.length, 0))
                    break;
                row->has_mem_target = 1;
                row->has_data_addr = !is_ctrl_xfer;
                row->mem_target_addr = (uint64_t)mem_addr;
                if (resolve_disasm_target((uint64_t)mem_addr, offset, &mem_off))
                    row->mem_target_offset = mem_off;
                if (decoder->follow_pointers && is_ctrl_xfer && !row->has_branch_target &&
                    instruction.meta.branch_type == ZYDIS_BRANCH_TYPE_NEAR &&
                    operands[op_i].mem.segment != ZYDIS_REGISTER_FS &&
                    operands[op_i].mem.segment != ZYDIS_REGISTER_GS)
                    follow_pointer(info, row, operands[op_i].size / 8);
                break;
            }
        }
        return instruction.length;
    }

    const uint8_t *bytes = code;
    size_t available = length;
    if (cs_disasm_iter(decoder->capstone, &bytes, &length, &address, decoder->instruction) &&
        decoder->instruction->size && decoder->instruction->size <= available) {
        snprintf(text, DISASSEMBLED_BUFFER_SIZE, "%s%s%.94s",
                 decoder->instruction->mnemonic, decoder->instruction->op_str[0] ? " " : "",
                 decoder->instruction->op_str);
        extract_capstone_branch(decoder, row);
        return decoder->instruction->size;
    }

invalid:
    snprintf(text, DISASSEMBLED_BUFFER_SIZE, "db %02X", code[0]);
    return 1;
}

/* Decode the row at *offset and advance past it. */
static void decode_row(instructionDecoder *decoder, size_t *offset, size_t anchor,
                       disassemblerRow *row) {
    row->start_byte = *offset;
    *offset += decode_instruction(decoder, *offset, anchor, row);
    row->end_byte = *offset;
}

/* Find where to decode from to reach position with at least rows instructions,
   and the state they leave, before it. Variable-length backward decoding is
   heuristic; stay in the mapped region and align fixed-width architectures. */
static size_t lookback_offset(const instructionDecoder *decoder, size_t position, size_t rows) {
    size_t offset = position > DISASSEMBLY_LOOKBACK ? position - DISASSEMBLY_LOOKBACK : 0;
    size_t maximum = global_cfg.architecture == ARCH_X86
        ? ZYDIS_MAX_INSTRUCTION_LENGTH : MAX_INSTRUCTION_BYTES;
    offset = rows > offset / maximum ? 0 : offset - rows * maximum;
    binaryRegion region;
    if (architecture_region(position, &region) && offset < region.offset)
        offset = region.offset;
    size_t alignment = decoder->alignment;
    if (architecture_region(offset, &region)) {
        size_t remainder = (region.address % alignment +
                            (offset - region.offset) % alignment) % alignment;
        if (remainder <= offset - region.offset)
            offset -= remainder;
    } else {
        offset -= offset % alignment;
    }
    return offset;
}

static void list_from(size_t start, int follow_pointers,
                      int (*visit)(const disassemblerRow *row, void *context), void *context) {
    if (start >= global_cfg.num_bytes)
        return;
    instructionDecoder decoder;
    if (!decoder_init(&decoder))
        die_safely("Failed to initialize disassembler");
    decoder.follow_pointers = follow_pointers;
    disassemblerRow row;
    /* Start may lie in a Thumb IT block, which only earlier rows reveal. */
    for (size_t offset = lookback_offset(&decoder, start, 0); offset < start;)
        decode_row(&decoder, &offset, start, &row);
    do {
        decode_row(&decoder, &start, global_cfg.num_bytes, &row);
    } while (visit(&row, context) && start < global_cfg.num_bytes);
    decoder_free(&decoder);
}

void disassemble_from(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context) {
    list_from(start, 1, visit, context);
}

void disassemble_scan(size_t start, int (*visit)(const disassemblerRow *row, void *context),
                      void *context) {
    list_from(start, 0, visit, context);
}

int disassembler_instruction_at(size_t offset, size_t *start, size_t *end) {
    if (offset >= global_cfg.num_bytes || !global_cfg.disassembler_buffer)
        return 0;
    disassemble_block(offset);
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        const disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte <= offset && offset < row->end_byte) {
            *start = row->start_byte;
            *end = row->end_byte;
            return 1;
        }
    }
    return 0;
}

void disassembler_clear_cache(void) {
    if (global_cfg.disassembler_buffer && global_cfg.screenrows) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
    }
}

void disassembler_bytes_changed(size_t offset) {
    if (!global_cfg.disassembler_buffer)
        return;
    for (size_t i = 0; i < global_cfg.screenrows; ++i)
        if (global_cfg.disassembler_buffer[i].start_byte > offset)
            global_cfg.disassembler_buffer[i] = (disassemblerRow){0};
}

void disassembler_toggle_syntax(void) {
    global_cfg.intel_syntax = !global_cfg.intel_syntax;
    disassembler_clear_cache();
    editor_set_status_message("x86 syntax: %s", global_cfg.intel_syntax ? "Intel" : "AT&T");
}

void disassembler_force_resync(size_t offset) {
    if (!global_cfg.num_bytes || offset >= global_cfg.num_bytes)
        return;
    global_cfg.disasm_sync_active = 1;
    global_cfg.disasm_sync_offset = offset;
    disassembler_clear_cache();
    editor_set_status_message("Resynced at %zx", offset);
}

/* Without N, which repeats a search. */
static const char default_jump_table[] = "0123456789ABCDEFGHIJKLMOPQRSTUVWXYZ";

static const char *jump_table(void) {
    return global_cfg.jump_table[0] ? global_cfg.jump_table : default_jump_table;
}

int disassembler_set_jump_table(const char *keys) {
    char table[JUMP_TABLE_MAX + 1] = {0};
    size_t length = keys ? strlen(keys) : 0;
    if (!length || length > JUMP_TABLE_MAX)
        return 0;
    for (size_t i = 0; i < length; ++i) {
        char key = keys[i];
        if (key >= 'a' && key <= 'z')
            key = (char)(key - 'a' + 'A');
        if (!((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z')) || strchr(table, key))
            return 0;
        table[i] = key;
    }
    memcpy(global_cfg.jump_table, table, sizeof(table));
    disassembler_clear_cache();
    return 1;
}

int disassembler_jump_key(int key) {
    if (key == jump_table()[0]) {
        disassembler_jump_back();
        return 1;
    }
    return key > 0 && key < 127 && disassembler_jump_follow((char)key);
}

int disassembler_jump_follow(char key) {
    if (!global_cfg.disassembler_buffer || !key)
        return 0;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        const disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte < row->end_byte && row->has_branch_target &&
            row->jump_key == key && row->branch_target < global_cfg.num_bytes) {
            if (global_cfg.jump_stack_count >= JUMP_STACK_MAX) {
                memmove(global_cfg.jump_stack, global_cfg.jump_stack + 1,
                        (JUMP_STACK_MAX - 1) * sizeof(global_cfg.jump_stack[0]));
                global_cfg.jump_stack_count = JUMP_STACK_MAX - 1;
            }
            global_cfg.jump_stack[global_cfg.jump_stack_count++] = global_cfg.cur_byte;
            global_cfg.disasm_sync_active = 0;
            global_cfg.cur_byte = row->branch_target;
            switch_mode();
            editor_set_status_message("Jumped [%c] to %zx (%c/BkSp returns)",
                                      key, row->branch_target, jump_table()[0]);
            return 1;
        }
    }
    return 0;
}

int disassembler_jump_back(void) {
    if (!global_cfg.jump_stack_count) {
        editor_set_status_message("Jump stack is empty");
        return 0;
    }
    size_t target = global_cfg.jump_stack[--global_cfg.jump_stack_count];
    if (target > global_cfg.num_bytes)
        target = global_cfg.num_bytes;
    global_cfg.disasm_sync_active = 0;
    global_cfg.cur_byte = target;
    switch_mode();
    editor_set_status_message("Returned to %zx", target);
    return 1;
}

static const char *lookup_target_name(size_t offset, uint64_t address, int object) {
    const char *name;
    if (offset != SIZE_MAX && (name = names_get_symbol(offset)))
        return name;
    if (object)
        return offset != SIZE_MAX ? executable_symbol_at((uint64_t)offset) : NULL;
    if (global_cfg.has_rebase)
        address -= (uint64_t)global_cfg.rebase_delta;
    return executable_symbol_at(address);
}

const char *disassembler_indirect_target_name(const disassemblerRow *row) {
    if (!row || !row->branch_is_indirect || !row->has_branch_target)
        return NULL;
    return lookup_target_name(row->branch_target, row->branch_target_addr,
                              architecture_is_object_file());
}

/* The import that a stub at this offset jumps to, or NULL if there is no such stub. A
   linker makes one for calls that were compiled without knowing that they leave the file. */
static const char *lookup_import_stub(size_t offset, uint64_t address) {
    uint8_t code[16] = {0};
    byteSource file = file_source_optional();
    if (global_cfg.architecture != ARCH_X86 || offset >= file.size ||
        (global_cfg.disassembler_mode != MODE_LONG_COMPAT_32 &&
         global_cfg.disassembler_mode != MODE_LONG_COMPAT_64))
        return NULL;
    size_t available = file.size - offset < sizeof(code) ? file.size - offset : sizeof(code);
    if (!source_read(&file, offset, code, available))
        return NULL;
    int code_64 = global_cfg.disassembler_mode == MODE_LONG_COMPAT_64;
    size_t at = 0;
    if (!memcmp(code, code_64 ? "\xF3\x0F\x1E\xFA" : "\xF3\x0F\x1E\xFB", 4))
        at = 4;                         /* endbr64, endbr32 */
    if (code[at] == 0xF2)
        at++;                           /* bnd */
    if (code_64 && code[at] == 0x48)
        at++;                           /* REX.W, which changes nothing */
    if (code[at] != 0xFF || code[at + 1] != 0x25 || at + 6 > available)
        return NULL;
    uint32_t operand = read_le32(code + at + 2);
    uint64_t slot = code_64 ? address + at + 6 + (uint64_t)(int64_t)(int32_t)operand
                            : addressing_stored_to_local(operand);
    if (global_cfg.has_rebase)
        slot -= (uint64_t)global_cfg.rebase_delta;
    return executable_is_import_slot(slot) ? executable_symbol_at(slot) : NULL;
}

const char *disassembler_operand_name(const disassemblerRow *row) {
    if (!row)
        return NULL;
    if (row->has_data_addr) {
        size_t offset;
        if (!resolve_disasm_target(row->mem_target_addr, row->start_byte, &offset))
            offset = SIZE_MAX;
        return lookup_target_name(offset, row->mem_target_addr, architecture_is_object_file());
    }
    int memory = row->mem_is_call || row->mem_is_jump;
    if (!row->has_branch_addr && !memory)
        return NULL;
    const binaryInfo *info = architecture_binary_info();
    const char *name;
    if (info && info->is_object &&
        executable_relocation_name(row->start_byte, row->end_byte, &name))
        return name;
    int object = architecture_is_object_file();
    if (memory)
        return lookup_target_name(row->mem_target_offset, row->mem_target_addr, object);
    name = lookup_target_name(row->has_branch_target ? row->branch_target : SIZE_MAX,
                              row->branch_target_addr, object);
    return name || object || !row->has_branch_target
        ? name : lookup_import_stub(row->branch_target, row->branch_target_addr);
}

void free_disassembler_buffer(void) {
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
}

static void reverse_rows(size_t start, size_t end) {
    while (start < end && start < --end) {
        disassemblerRow temporary = global_cfg.disassembler_buffer[start];
        global_cfg.disassembler_buffer[start++] = global_cfg.disassembler_buffer[end];
        global_cfg.disassembler_buffer[end] = temporary;
    }
}

/* Decode the rows from *offset through the one that holds last, and keep the final
   capacity of them at the top of the buffer. Returns how many there are. */
static size_t decode_history(instructionDecoder *decoder, size_t *offset, size_t last,
                             size_t anchor, size_t capacity) {
    size_t count = 0;
    size_t next = 0;
    /* Decode once in order: Thumb IT blocks carry decoder state between rows. */
    while (*offset <= last) {
        decode_row(decoder, offset, anchor, &global_cfg.disassembler_buffer[next]);
        next = (next + 1) % capacity;
        if (count < capacity)
            count++;
    }
    if (count == capacity && next) {
        reverse_rows(0, next);
        reverse_rows(next, capacity);
        reverse_rows(0, capacity);
    }
    return count;
}

/* Whether offset is inside a run of padding that PackNops or PackInt3 shows as one row. */
static int inside_packed_run(size_t offset) {
    uint8_t byte = file_byte(offset);
    return global_cfg.architecture == ARCH_X86 && byte == file_byte(offset - 1) &&
           ((global_cfg.pack_nops && byte == 0x90) || (global_cfg.pack_int3 && byte == 0xCC));
}

/* The top count rows start at a region, where decoding has to start afresh. Put the rows
   that end there above them, up to capacity in all, so that the cursor stays centered. */
static size_t decode_before_region(size_t start, size_t count, size_t capacity) {
    disassemblerRow *rows = global_cfg.disassembler_buffer;
    while (start && count < capacity && !inside_packed_run(start)) {
        instructionDecoder decoder;
        if (!decoder_init(&decoder))
            die_safely("Failed to initialize disassembler");
        decoder.follow_pointers = 1;
        size_t missing = capacity - count;
        size_t end = start;
        start = lookback_offset(&decoder, end - 1, capacity);
        size_t offset = start;
        memmove(rows + missing, rows, count * sizeof(*rows));
        size_t added = decode_history(&decoder, &offset, end - 1, end, missing);
        memmove(rows + added, rows + missing, count * sizeof(*rows));
        count += added;
        decoder_free(&decoder);
    }
    return count;
}

int disassemble_block(size_t cur_byte) {
    if (!global_cfg.disassembler_buffer || !global_cfg.screenrows)
        return EXIT_SUCCESS;
    if (cur_byte >= global_cfg.num_bytes) {
        memset(global_cfg.disassembler_buffer, 0,
               global_cfg.screenrows * sizeof(disassemblerRow));
        return EXIT_SUCCESS;
    }

    int synced = 0;
    if (global_cfg.disasm_sync_active) {
        if (cur_byte == global_cfg.disasm_sync_offset)
            synced = 1;
        else
            global_cfg.disasm_sync_active = 0;
    }

    instructionDecoder decoder;
    if (!decoder_init(&decoder))
        die_safely("Failed to initialize disassembler");
    decoder.follow_pointers = 1;
    size_t context_rows = global_cfg.screenrows / 2;
    size_t read_offset = lookback_offset(&decoder, cur_byte, context_rows);
    /* Preserve known entry and cached instruction boundaries. */
    size_t anchor = synced ? cur_byte : global_cfg.num_bytes;
    if (!synced) {
        const binaryInfo *info = decoder.info;
        if (info && info->has_entry && read_offset <= info->entry_offset &&
            info->entry_offset <= cur_byte)
            anchor = info->entry_offset;
        for (size_t row = 0; row < global_cfg.screenrows; ++row) {
            const disassemblerRow *cached = &global_cfg.disassembler_buffer[row];
            if (cached->start_byte <= cur_byte && read_offset < cached->end_byte &&
                cached->start_byte < cached->end_byte && cached->end_byte <= global_cfg.num_bytes) {
                if (cached->start_byte < anchor)
                    anchor = cached->start_byte;
                if (read_offset > anchor)
                    read_offset = anchor;
                break;
            }
        }
    }

    size_t first_offset = read_offset;
    size_t output_row = decode_history(&decoder, &read_offset, cur_byte, anchor,
                                       context_rows + 1);
    output_row = decode_before_region(first_offset, output_row, context_rows + 1);
    memset(global_cfg.disassembler_buffer + output_row, 0,
           (global_cfg.screenrows - output_row) * sizeof(disassemblerRow));
    while (read_offset < global_cfg.num_bytes && output_row < global_cfg.screenrows)
        decode_row(&decoder, &read_offset, anchor, &global_cfg.disassembler_buffer[output_row++]);
    decoder_free(&decoder);

    /* Assign one-touch jump keys to visible branches. */
    const char *next_key = jump_table() + 1;
    for (size_t i = 0; i < global_cfg.screenrows; ++i) {
        disassemblerRow *row = &global_cfg.disassembler_buffer[i];
        if (row->start_byte < row->end_byte && row->has_branch_target && *next_key)
            row->jump_key = *next_key++;
        else
            row->jump_key = '\0';
    }
    return EXIT_SUCCESS;
}
