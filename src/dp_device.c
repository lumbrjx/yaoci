#include <linux/bpf.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/*
 * This file performs two separate jobs during container creation:
 *
 * 1. Validate the ordered OCI device rules.
 * 2. Encode them as a cgroup-device BPF program and attach it.
 *
 * The program keeps a mask of allowed read/write/mknod bits, starts it at
 * "nothing allowed", and applies every matching rule in order: an allow rule
 * sets its bits, a deny rule clears them. A request is allowed only when every
 * bit it asks for is in the mask, so later rules override earlier ones for the
 * bits they name and each permission is decided independently.
 */

#define DEVICE_PROGRAM_FIXED_INSNS 16
#define DEVICE_PROGRAM_RULE_INSNS 4
#define DEVICE_PROGRAM_MAX                                                \
  (DEVICE_PROGRAM_FIXED_INSNS +                                          \
   CGROUP_DEVICE_RULE_MAX * DEVICE_PROGRAM_RULE_INSNS)

/** Bounded eBPF instruction builder for one cgroup device policy. */
struct device_program {
  struct bpf_insn instructions[DEVICE_PROGRAM_MAX];
  size_t count;
  bool full;
};

/** Construct one eBPF instruction without architecture-specific assembly. */
static struct bpf_insn instruction(unsigned code, unsigned destination,
                                   unsigned source, int offset, int value) {
  /*
   * The opcode decides which fields are meaningful. Register operations use
   * source, constant operations use value, and loads or jumps use offset.
   */
  return (struct bpf_insn){.code = (__u8)code,
                           .dst_reg = (__u8)destination,
                           .src_reg = (__u8)source,
                           .off = (__s16)offset,
                           .imm = (__s32)value};
}

/** Append one instruction and return its index for later branch patching. */
static size_t emit(struct device_program *program, struct bpf_insn value) {
  size_t index = program->count;

  if (program->count >= DEVICE_PROGRAM_MAX) {
    program->full = true;
    return 0;
  }
  program->instructions[program->count++] = value;
  return index;
}

/** Patch a conditional branch to skip to the current program end. */
static void skip_to_end(struct device_program *program, size_t branch) {
  size_t distance;

  if (program->full || branch >= program->count)
    return;
  distance = program->count - branch - 1;
  if (distance > INT16_MAX) {
    program->full = true;
    return;
  }
  program->instructions[branch].off = (__s16)distance;
}

/** Emit the device type, access, major, and minor context loads. */
static void begin_program(struct device_program *program) {
  /* R1 is the kernel-provided pointer to struct bpf_cgroup_dev_ctx. */
  /* R2 = context->access_type, with access and type still packed together. */
  emit(program,
       instruction(BPF_LDX | BPF_W | BPF_MEM, BPF_REG_2, BPF_REG_1,
                   offsetof(struct bpf_cgroup_dev_ctx, access_type), 0));
  /* Keep a second copy because the next two operations extract both halves. */
  emit(program,
       instruction(BPF_ALU64 | BPF_MOV | BPF_X, BPF_REG_3, BPF_REG_2, 0, 0));
  /* R3 = requested r/w/m bits stored in the upper 16 bits. */
  emit(program, instruction(BPF_ALU64 | BPF_RSH | BPF_K, BPF_REG_3, 0, 0, 16));
  /* R2 = character or block type stored in the lower 16 bits. */
  emit(program,
       instruction(BPF_ALU64 | BPF_AND | BPF_K, BPF_REG_2, 0, 0, UINT16_MAX));
  /* R4 and R5 receive the device's major and minor numbers. */
  emit(program, instruction(BPF_LDX | BPF_W | BPF_MEM, BPF_REG_4, BPF_REG_1,
                            offsetof(struct bpf_cgroup_dev_ctx, major), 0));
  emit(program, instruction(BPF_LDX | BPF_W | BPF_MEM, BPF_REG_5, BPF_REG_1,
                            offsetof(struct bpf_cgroup_dev_ctx, minor), 0));
  /* R6 = permissions granted so far; the policy starts by granting nothing. */
  emit(program, instruction(BPF_ALU64 | BPF_MOV | BPF_K, BPF_REG_6, 0, 0, 0));
}

/** Translate the normalized device kind into the kernel context value. */
static unsigned device_type(enum cgroup_device_type type) {
  if (type == CGROUP_DEVICE_BLOCK)
    return BPF_DEVCG_DEV_BLOCK;
  if (type == CGROUP_DEVICE_CHAR)
    return BPF_DEVCG_DEV_CHAR;
  return 0;
}

/** Emit one ordered rule: when the device matches, update the granted mask. */
static void emit_rule(struct device_program *program,
                      const struct cgroup_device_rule *rule) {
  /* One rule can skip itself on type, major, or minor. */
  size_t branches[3];
  size_t branch_count = 0;
  size_t index;
  unsigned type = device_type(rule->type);

  /* Each failed comparison is patched below to continue at the next rule. */
  if (type != 0)
    branches[branch_count++] =
        emit(program, instruction(BPF_JMP | BPF_JNE | BPF_K, BPF_REG_2, 0, 0,
                                  (int)type));
  /* An unset number is a wildcard, so it requires no comparison. */
  if (rule->major_set)
    branches[branch_count++] =
        emit(program, instruction(BPF_JMP | BPF_JNE | BPF_K, BPF_REG_4, 0, 0,
                                  (int)rule->major));
  if (rule->minor_set)
    branches[branch_count++] =
        emit(program, instruction(BPF_JMP | BPF_JNE | BPF_K, BPF_REG_5, 0, 0,
                                  (int)rule->minor));
  /* A matching rule grants or revokes exactly the bits it names. */
  if (rule->allow)
    emit(program, instruction(BPF_ALU64 | BPF_OR | BPF_K, BPF_REG_6, 0, 0,
                              (int)rule->access));
  else
    emit(program, instruction(BPF_ALU64 | BPF_AND | BPF_K, BPF_REG_6, 0, 0,
                              (int)~rule->access));
  /* The next instruction is now known, so failed checks can jump to it. */
  for (index = 0; index < branch_count; index++)
    skip_to_end(program, branches[index]);
}

/** Finish: allow only when every requested bit is in the granted mask. */
static void finish_program(struct device_program *program) {
  /* R0 = requested & granted; equal to the request means nothing was refused. */
  emit(program,
       instruction(BPF_ALU64 | BPF_MOV | BPF_X, BPF_REG_0, BPF_REG_3, 0, 0));
  emit(program,
       instruction(BPF_ALU64 | BPF_AND | BPF_X, BPF_REG_0, BPF_REG_6, 0, 0));
  /* Skip the allow block (two instructions) when a requested bit is missing. */
  emit(program, instruction(BPF_JMP | BPF_JNE | BPF_X, BPF_REG_0, BPF_REG_3, 2,
                            0));
  emit(program, instruction(BPF_ALU64 | BPF_MOV | BPF_K, BPF_REG_0, 0, 0, 1));
  emit(program, instruction(BPF_JMP | BPF_EXIT, 0, 0, 0, 0));
  emit(program, instruction(BPF_ALU64 | BPF_MOV | BPF_K, BPF_REG_0, 0, 0, 0));
  emit(program, instruction(BPF_JMP | BPF_EXIT, 0, 0, 0, 0));
}

/** Compile the ordered rules into a verifier-safe eBPF program. */
static struct device_program
make_program(const struct cgroup_device_policy *policy) {
  struct device_program program = {0};
  size_t index;

  /* First unpack the kernel request into R2=type, R3=access, R4/R5=IDs. */
  begin_program(&program);
  for (index = 0; index < policy->rule_count; index++)
    emit_rule(&program, &policy->rules[index]);
  finish_program(&program);
  return program;
}

/** Invoke one raw bpf operation through the data-plane boundary. */
static int bpf_command(enum bpf_cmd command, union bpf_attr *attributes) {
  return (int)syscall(SYS_bpf, command, attributes, sizeof(*attributes));
}

/** Load one cgroup-device program and return its owned descriptor. */
static int load_program(const struct device_program *program) {
  static const char license[] = "GPL";
  union bpf_attr attributes;

  memset(&attributes, 0, sizeof(attributes));
  /* BPF_PROG_LOAD verifies the instructions and returns a program descriptor. */
  attributes.prog_type = BPF_PROG_TYPE_CGROUP_DEVICE;
  attributes.expected_attach_type = BPF_CGROUP_DEVICE;
  attributes.insn_cnt = (__u32)program->count;
  attributes.insns = (__u64)(uintptr_t)program->instructions;
  attributes.license = (__u64)(uintptr_t)license;
  return bpf_command(BPF_PROG_LOAD, &attributes);
}

/** Attach one loaded program to an open cgroup-v2 directory. */
static bool attach_program(int cgroup, int program) {
  union bpf_attr attributes;

  memset(&attributes, 0, sizeof(attributes));
  /* Every device operation by a member of this cgroup now runs the program. */
  attributes.target_fd = (__u32)cgroup;
  attributes.attach_bpf_fd = (__u32)program;
  attributes.attach_type = BPF_CGROUP_DEVICE;
  return bpf_command(BPF_PROG_ATTACH, &attributes) == 0;
}

/** Return whether a normalized device policy is safe to compile. */
static bool valid_policy(const struct cgroup_device_policy *policy) {
  const unsigned all_access =
      CGROUP_DEVICE_MKNOD | CGROUP_DEVICE_READ | CGROUP_DEVICE_WRITE;
  size_t index;

  if (policy->rule_count > CGROUP_DEVICE_RULE_MAX)
    return false;
  for (index = 0; index < policy->rule_count; index++) {
    const struct cgroup_device_rule *rule = &policy->rules[index];

    if (rule->type > CGROUP_DEVICE_CHAR || rule->access == 0 ||
        (rule->access & ~all_access) != 0 || rule->major > 1048575 ||
        rule->minor > 1048575)
      return false;
  }
  return true;
}

enum error_code
dp_cgroup_set_devices(struct dp_cgroup cgroup,
                      const struct cgroup_resources *resources) {
  struct device_program program;
  enum error_code error = ERROR_NONE;
  int descriptor;

  if (cgroup.directory < 0 || resources == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (!valid_policy(&resources->devices))
    return ERROR_CGROUP_CONFIG;
  if (resources->devices.rule_count == 0)
    return ERROR_NONE;
  program = make_program(&resources->devices);
  if (program.full)
    return ERROR_CGROUP_RESOURCES;
  descriptor = load_program(&program);
  if (descriptor < 0)
    return ERROR_CGROUP_RESOURCES;
  if (!attach_program(cgroup.directory, descriptor))
    error = ERROR_CGROUP_RESOURCES;
  /* The cgroup attachment owns a kernel reference after a successful attach. */
  if (close(descriptor) == -1 && !error)
    error = ERROR_CGROUP_RESOURCES;
  return error;
}
