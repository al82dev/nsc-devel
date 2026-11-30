"""512-bit SIMD probe, compared in the assembly instead of run: the host has no AVX-512.

The probe program (sysv-zmm/) is built at each level with a CPU level that has AVX-512 and linked against the C side,
so every symbol resolves, but it is never run. Its object is disassembled next to zmmref.c, which writes the same
boundaries in C, built by the C compiler with -mavx512f. For every boundary the script compares both sides:

- a call to a C function or through a C function pointer: the vector argument registers set before the call (the
  general argument registers Clang sets must be set too; nsc may use others as temporaries at O0), the bytes of the
  outgoing argument area written before it, and the result registers read after it;
- an export or a callback: the argument registers read before they are written, the incoming stack argument bytes
  read (by the argument of the reference caller they fall in), and the result register written last before the
  return, with its width.

Calls to local functions and local jumps are followed, so that a boundary split into private functions (O0) is read
as one. The probe computes every argument between two calls: a result passed on unchanged to the next call is not
seen as set.

Usage: zmm_compare.py --nsc <nsc> --cc <clang> --ar <llvm-ar> --objdump <llvm-objdump> --stdlib <stdlib O0 folder>
                      --work <folder> [--levels O0 O1 O2 O3] [--probe <folder>]
"""

import argparse
import pathlib
import re
import sys

import linux_test_support

IMPORTS = ["c_f16_sum", "c_f16_make", "c_mixed", "c_l8_twice", "c_nine", "c_late"]
EXPORTS = ["ns_f16_sum", "ns_f16_make", "ns_mixed", "ns_l8_twice", "ns_nine", "ns_late"]
POINTER_CALLER = "ref_call_pointer"
CALLBACK_REFERENCE = "ref_callback"
CALLBACK_SUFFIX = "__c_boundary.sysv"
GENERAL_ARGUMENTS = ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]
RESULT_REGISTERS = ["v0", "v1", "rax", "rdx"]
GENERAL_FAMILIES = {
    "rax": ["rax", "eax", "ax", "al"],
    "rcx": ["rcx", "ecx", "cx", "cl"],
    "rdx": ["rdx", "edx", "dx", "dl"],
    "rsi": ["rsi", "esi", "si", "sil"],
    "rdi": ["rdi", "edi", "di", "dil"],
    "r8": ["r8", "r8d", "r8w", "r8b"],
    "r9": ["r9", "r9d", "r9w", "r9b"],
}
VECTOR = re.compile(r"^%(x|y|z)mm(\d+)$")
MEMORY = re.compile(r"^(?P<offset>-?(0x)?[0-9a-f]+)?\((?P<base>%[a-z0-9]+)?(,(?P<index>%[a-z0-9]+))?(,\d)?\)$")
FUNCTION = re.compile(r"^(?P<address>[0-9a-f]+) <(?P<name>.+)>:$")
INSTRUCTION = re.compile(r"^\s+(?P<address>[0-9a-f]+):\s+(?P<text>.+)$")
RELOCATION = re.compile(r"^\s+[0-9a-f]+:\s+R_X86_64_\S+\s+(?P<symbol>[^\s+-]+)")
LOCAL_TARGET = re.compile(r"^(0x)?(?P<address>[0-9a-f]+)( <.*>)?$")
READ_ONLY = ("cmp", "test", "ucomis", "comis", "vucomis", "vcomis", "push", "vptest", "bt", "kortest")
MERGING = ("insert", "pinsr", "blend", "movhp", "movlp")
# Two-operand instructions that only write their destination; the others also read it.
WRITE_ONLY = ("mov", "lea", "pop", "set", "cvt", "rdtsc", "cqto", "cltq", "cltd")
WIDTH = {"x": 16, "y": 32, "z": 64}
FOLLOW_LIMIT = 4000


class Instruction:
    def __init__(self, address, text):
        self.address = address
        self.text = text
        self.target = None
        parts = text.split(None, 1)
        self.mnemonic = parts[0]
        self.operands = split_operands(parts[1]) if len(parts) > 1 else []


class Code:
    """The instructions of one object in address order, and the address of each named function."""

    def __init__(self):
        self.instructions = []
        self.position = {}
        self.functions = {}

    def add(self, instruction):
        self.position[instruction.address] = len(self.instructions)
        self.instructions.append(instruction)


def split_operands(text):
    text = text.split("#", 1)[0].strip()
    text = re.sub(r"\{[^}]*\}", "", text).strip()
    operands = []
    depth = 0
    current = ""
    for character in text:
        if character == "(":
            depth += 1
        if character == ")":
            depth -= 1
        if (character == ","
                and depth == 0):
            operands.append(current.strip())
            current = ""
            continue
        current += character
    if current.strip():
        operands.append(current.strip())
    return operands


def register_name(operand):
    """The argument register an operand names: v<N> for a vector register, the 64-bit name for a general one."""
    if operand is None:
        return None
    match = VECTOR.match(operand)
    if match is not None:
        return "v" + match.group(2)
    name = operand.lstrip("%")
    for family, names in GENERAL_FAMILIES.items():
        if name in names:
            return family
    return name


def vector_width(operand):
    if operand is None:
        return 0
    match = VECTOR.match(operand)
    if match is None:
        return 0
    return WIDTH[match.group(1)]


def memory_operand(operand):
    if "(" not in operand:
        return None
    match = MEMORY.match(operand)
    if match is None:
        return None
    offset = match.group("offset") or "0"
    negative = offset.startswith("-")
    digits = offset.lstrip("-")
    value = int(digits, 16) if digits.startswith("0x") else int(digits)
    return -value if negative else value, match.group("base"), match.group("index")


def access_size(instruction, other):
    """Bytes a memory operand of the instruction touches, from its register operand or its mnemonic."""
    width = vector_width(other)
    mnemonic = instruction.mnemonic
    if (mnemonic.endswith("ss")
            and width == 16):
        return 4
    if (mnemonic.endswith("sd")
            and width == 16):
        return 8
    if (mnemonic in ("vmovq", "movq")
            and width == 16):
        return 8
    if (mnemonic in ("vmovd", "movd")
            and width == 16):
        return 4
    if width != 0:
        return width
    if mnemonic.endswith("q"):
        return 8
    if mnemonic.endswith("l"):
        return 4
    if mnemonic.endswith("w"):
        return 2
    if mnemonic.endswith("b"):
        return 1
    return 8


def disassemble(objdump, path):
    code, text = linux_test_support.run([objdump, "-d", "-r", "--no-show-raw-insn", str(path)])
    if code != 0:
        raise RuntimeError(text)
    result = Code()
    section = 0
    for line in text.splitlines():
        if line.startswith("Disassembly of section"):
            section += 1
            continue
        match = FUNCTION.match(line)
        if match is not None:
            name = match.group("name")
            if not name.startswith(".text"):
                result.functions[name] = (section, int(match.group("address"), 16))
            continue
        match = RELOCATION.match(line)
        if match is not None:
            if result.instructions:
                result.instructions[-1].target = match.group("symbol")
            continue
        match = INSTRUCTION.match(line)
        if match is not None:
            result.add(Instruction((section, int(match.group("address"), 16)), match.group("text").strip()))
    return result


def is_call(instruction):
    return instruction.mnemonic.startswith("call")


def is_return(instruction):
    return instruction.mnemonic.startswith("ret")


def is_jump(instruction):
    return instruction.mnemonic.startswith("jmp")


def ends_block(instruction):
    return (is_call(instruction)
            or is_return(instruction)
            or is_jump(instruction))


def local_target(code, instruction):
    """The address a call or jump goes to when it is in the object: a local address or a symbol defined there."""
    if instruction.target is not None:
        return code.functions.get(instruction.target)
    if not instruction.operands:
        return None
    match = LOCAL_TARGET.match(instruction.operands[0])
    if match is None:
        return None
    return instruction.address[0], int(match.group("address"), 16)


def zeroing_idiom(instruction):
    if len(instruction.operands) < 2:
        return False
    if not instruction.mnemonic.lstrip("v").startswith(("xor", "pxor", "sub")):
        return False
    return len(set(instruction.operands)) == 1


def reads_and_writes(instruction):
    """(registers read, register written, memory operands read, memory operands written) of one instruction."""
    operands = instruction.operands
    reads = []
    written = None
    memory_reads = []
    memory_writes = []
    if not operands:
        return reads, written, memory_reads, memory_writes
    destination = operands[-1]
    sources = operands[:-1]
    if (instruction.mnemonic.startswith(READ_ONLY)
            or is_call(instruction)):
        sources = operands
        destination = None
    register_operand = None
    for operand in operands:
        if operand.startswith("%"):
            register_operand = operand
    for operand in sources:
        location = memory_operand(operand)
        if location is not None:
            memory_reads.append((location, access_size(instruction, register_operand)))
            continue
        if zeroing_idiom(instruction):
            continue
        if operand.startswith("%"):
            reads.append(operand)
    if destination is not None:
        location = memory_operand(destination)
        if location is not None:
            memory_writes.append((location, access_size(instruction, register_operand)))
        elif destination.startswith("%"):
            written = destination
            legacy = not instruction.mnemonic.startswith("v")
            if (legacy
                    and not instruction.mnemonic.startswith(WRITE_ONLY)
                    and not zeroing_idiom(instruction)):
                reads.append(destination)
    for operand in operands:
        location = memory_operand(operand)
        if location is None:
            continue
        for register in (location[1], location[2]):
            if register is not None:
                reads.append(register)
    return reads, written, memory_reads, memory_writes


def argument_register(name):
    if name is None:
        return False
    if re.match(r"^v\d+$", name):
        return int(name[1:]) < 8
    return name in GENERAL_ARGUMENTS


def intervals(byte_set):
    result = []
    for value in sorted(byte_set):
        if (result
                and result[-1][1] == value):
            result[-1][1] = value + 1
            continue
        result.append([value, value + 1])
    return [tuple(item) for item in result]


def stack_address(location, aliases):
    """The offset from the current stack pointer a memory operand addresses, or None."""
    offset, base, index = location
    if index is not None:
        return None
    if base == "%rsp":
        return offset
    if base in aliases:
        return offset + aliases[base]
    return None


def path_to(code, start, position):
    """The instructions run from start to position, following local jumps; None when position is not reached."""
    path = []
    visited = set()
    current = start
    while (len(path) < FOLLOW_LIMIT
            and current < len(code.instructions)):
        if current == position:
            return path
        if current in visited:
            return None
        visited.add(current)
        instruction = code.instructions[current]
        path.append(current)
        if is_return(instruction):
            return None
        target = local_target(code, instruction)
        if (is_jump(instruction)
                and target in code.position):
            current = code.position[target]
            continue
        current += 1
    return None


def local_callers(code, entry):
    """The calls in the object to the function that starts at entry, skipping the padding before it."""
    while (entry < len(code.instructions)
            and code.instructions[entry].mnemonic.startswith("nop")):
        entry += 1
    if entry >= len(code.instructions):
        return []
    address = code.instructions[entry].address
    callers = []
    for position, instruction in enumerate(code.instructions):
        if (is_call(instruction)
                and local_target(code, instruction) == address):
            callers.append(position)
    return callers


def caller_footprint(code, position, depth=0):
    """What the caller does around the call at position: registers set, outgoing bytes written, result read."""
    instructions = code.instructions
    start = position
    while (start > 0
            and not ends_block(instructions[start - 1])):
        start -= 1
    window = list(range(start, position))
    region_start = start
    while (region_start > 0
            and not is_return(instructions[region_start - 1])):
        region_start -= 1
    path = path_to(code, region_start, position)
    passed = set()
    if path is not None:
        window = []
        reset = False
        for index in path:
            window.append(index)
            if is_call(instructions[index]):
                window = []
                reset = True
        # A private function (O0) can pass on registers its caller set: add what the caller set.
        callers = local_callers(code, region_start)
        if (not reset
                and callers
                and depth < 2):
            outer = caller_footprint(code, callers[0], depth + 1)
            passed.update(outer["vectors"])
            passed.update(outer["general"])
    end = position
    while (end + 1 < len(instructions)
            and not is_return(instructions[end])):
        end += 1
    loaded = set()
    for instruction in instructions[region_start:end + 1]:
        _, _, memory_reads, _ = reads_and_writes(instruction)
        for location, size in memory_reads:
            offset = stack_address(location, {})
            if offset is not None:
                loaded.update(range(offset, offset + size))
    registers = set()
    stored = set()
    aliases = {}
    for index in window:
        instruction = instructions[index]
        _, written, _, memory_writes = reads_and_writes(instruction)
        name = register_name(written)
        if argument_register(name):
            registers.add(name)
        for location, size in memory_writes:
            offset = stack_address(location, aliases)
            if offset is None:
                continue
            for byte in range(offset, offset + size):
                if byte not in loaded:
                    stored.add(byte)
        if written is not None:
            aliases.pop(written, None)
            if (instruction.mnemonic.startswith("mov")
                    and instruction.operands[0] == "%rsp"):
                aliases[written] = 0
    result = set()
    written_after = set()
    current = position + 1
    visited = set()
    while (current < len(instructions)
            and current not in visited):
        visited.add(current)
        instruction = instructions[current]
        target = local_target(code, instruction)
        if (is_jump(instruction)
                and target in code.position):
            current = code.position[target]
            continue
        if ends_block(instruction):
            break
        current += 1
        reads, written, _, _ = reads_and_writes(instruction)
        for operand in reads:
            name = register_name(operand)
            if (name in RESULT_REGISTERS
                    and name not in written_after):
                result.add(name)
        if written is not None:
            written_after.add(register_name(written))
    vectors = sorted(name for name in registers if name.startswith("v"))
    general = sorted(name for name in registers | passed if not name.startswith("v"))
    passed_vectors = sorted(name for name in passed - registers if name.startswith("v"))
    tail = is_jump(instructions[position])
    # A result passed on to the next call without being read is not compared.
    return {"vectors": vectors, "passed": passed_vectors, "general": general, "stack": intervals(stored),
            "result": None if tail or not result else sorted(result)}


def same_call(actual, expected):
    """The vectors, the stack bytes and the result agree, and every general register Clang sets is set.

    The vector registers written next to the call must be those of Clang. Those a private function (O0) receives from
    its caller and passes on may include temporaries of that caller, so they only have to cover the rest."""
    if actual is None:
        return False
    if not set(actual["vectors"]).issubset(expected["vectors"]):
        return False
    if not set(expected["vectors"]).issubset(set(actual["vectors"]) | set(actual["passed"])):
        return False
    if not set(expected["general"]).issubset(actual["general"]):
        return False
    if actual["stack"] != expected["stack"]:
        return False
    if (actual["result"] is None
            or expected["result"] is None):
        return True
    return actual["result"] == expected["result"]


def immediate(operand):
    text = operand.lstrip("$")
    return int(text, 16) if text.startswith("0x") else int(text)


def callee_footprint(code, address):
    """What a function reads of its arguments before its first outside call, following local calls and jumps."""
    read = set()
    written = set()
    stack_bytes = set()
    state = {"depth": 0, "frame": None, "known": True}
    position = code.position[address]
    visited = set()
    steps = 0
    returns = []
    instructions = code.instructions
    while (position < len(instructions)
            and steps < FOLLOW_LIMIT):
        steps += 1
        instruction = instructions[position]
        if is_return(instruction):
            if not returns:
                break
            # Back from a local call: the argument registers no longer hold arguments.
            position = returns.pop()
            state["depth"] += 8
            state["frame"] = None
            written.update("v%d" % number for number in range(8))
            written.update(GENERAL_ARGUMENTS)
            continue
        if position in visited:
            break
        visited.add(position)
        reads, destination, memory_reads, _ = reads_and_writes(instruction)
        for operand in reads:
            name = register_name(operand)
            if (argument_register(name)
                    and name not in written):
                read.add(name)
        for (offset, base, index), size in memory_reads:
            entry = None
            if (base == "%rsp"
                    and index is None
                    and state["known"]):
                entry = offset + state["depth"]
            if (base == "%rbp"
                    and index is None
                    and state["frame"] is not None):
                entry = offset + state["frame"]
            if (entry is not None
                    and entry >= 8):
                stack_bytes.update(range(entry - 8, entry - 8 + size))
        target = local_target(code, instruction)
        if (is_call(instruction)
                or is_jump(instruction)):
            if (target is None
                    or target not in code.position):
                break
            if is_call(instruction):
                state["depth"] -= 8
                returns.append(position + 1)
            position = code.position[target]
            continue
        track_stack(instruction, state)
        if destination is not None:
            written.add(register_name(destination))
        position += 1
    return {"registers": sorted(read), "stack_bytes": stack_bytes}


def track_stack(instruction, state):
    mnemonic = instruction.mnemonic
    operands = instruction.operands
    if mnemonic.startswith("push"):
        state["depth"] -= 8
    if mnemonic.startswith("pop"):
        state["depth"] += 8
    if len(operands) != 2:
        return
    if (operands[1] == "%rsp"
            and operands[0].startswith("$")):
        if mnemonic.startswith("sub"):
            state["depth"] -= immediate(operands[0])
        if mnemonic.startswith("add"):
            state["depth"] += immediate(operands[0])
        if mnemonic.startswith("and"):
            state["known"] = False
    if (mnemonic.startswith("mov")
            and operands == ["%rsp", "%rbp"]):
        state["frame"] = state["depth"]


def returned_register(code, address, register):
    """The width of the last write of register before the first return, following local calls and jumps."""
    position = code.position[address]
    visited = set()
    last = 0
    steps = 0
    returns = []
    instructions = code.instructions
    while (position < len(instructions)
            and steps < FOLLOW_LIMIT):
        steps += 1
        instruction = instructions[position]
        if position in visited:
            break
        visited.add(position)
        if is_return(instruction):
            if not returns:
                return last
            position = returns.pop()
            continue
        _, written, _, _ = reads_and_writes(instruction)
        if register_name(written) == register:
            last = vector_width(written) if register.startswith("v") else 8
        target = local_target(code, instruction)
        transfer = (is_jump(instruction)
                    or is_call(instruction))
        if (transfer
                and target in code.position):
            if is_call(instruction):
                returns.append(position + 1)
            position = code.position[target]
            continue
        position += 1
    return last


def result_of(code, address):
    """The register and width of the result of a reference function: v0 or rax, written last before the return."""
    vector = returned_register(code, address, "v0")
    general = returned_register(code, address, "rax")
    if vector != 0:
        return "v0", vector
    if general != 0:
        return "rax", general
    return None, 0


def slots(stack_bytes, layout):
    """The outgoing argument intervals of the reference caller that the bytes fall in; None if one falls in none."""
    touched = set()
    for byte in stack_bytes:
        found = None
        for begin, end in layout:
            if begin <= byte < end:
                found = (begin, end)
        if found is None:
            return None
        touched.add(found)
    return sorted(touched)


def calls_to(code, symbol):
    positions = []
    for position, instruction in enumerate(code.instructions):
        if instruction.target != symbol:
            continue
        if (is_call(instruction)
                or is_jump(instruction)):
            positions.append(position)
    return positions


def first_call_in(code, name, symbol):
    section, address = code.functions[name]
    for position in range(code.position[(section, address)], len(code.instructions)):
        instruction = code.instructions[position]
        if (symbol is None
                and is_call(instruction)
                and instruction.operands[0].startswith("*")):
            return position
        if (symbol is not None
                and instruction.target == symbol):
            return position
    return None


def indirect_calls(code):
    positions = []
    for position, instruction in enumerate(code.instructions):
        if (is_call(instruction)
                and instruction.operands
                and instruction.operands[0].startswith("*")):
            positions.append(position)
    return positions


def compare_level(level, program, reference):
    failures = []
    layouts = {}
    for symbol in IMPORTS:
        expected = caller_footprint(reference, first_call_in(reference, "ref_call_" + symbol, symbol))
        layouts[symbol] = expected["stack"]
        positions = calls_to(program, symbol)
        if not positions:
            failures.append("%s call %s: no call in the object" % (level, symbol))
        for position in positions:
            actual = caller_footprint(program, position)
            if not same_call(actual, expected):
                failures.append("%s call %s: nsc %s, clang %s" % (level, symbol, actual, expected))
    expected = caller_footprint(reference, first_call_in(reference, POINTER_CALLER, None))
    pointer_calls = 0
    for position in indirect_calls(program):
        actual = caller_footprint(program, position)
        if not actual["vectors"]:
            continue
        pointer_calls += 1
        if not same_call(actual, expected):
            failures.append("%s pointer call: nsc %s, clang %s" % (level, actual, expected))
    if pointer_calls == 0:
        failures.append("%s pointer call: no call through a pointer with vector arguments" % level)
    for symbol in EXPORTS:
        layout = layouts.get(symbol.replace("ns_", "c_", 1), [])
        failures.extend(compare_callee(level, symbol, program, symbol, reference, symbol, layout))
    callbacks = [name for name in program.functions if name.endswith(CALLBACK_SUFFIX)]
    if not callbacks:
        failures.append("%s callback: no System V callback in the object" % level)
    for name in callbacks:
        failures.extend(compare_callee(level, "callback", program, name, reference, CALLBACK_REFERENCE, []))
    return failures


def compare_callee(level, label, program, name, reference, reference_name, layout):
    if name not in program.functions:
        return ["%s %s: not in the object" % (level, label)]
    actual = callee_footprint(program, program.functions[name])
    expected = callee_footprint(reference, reference.functions[reference_name])
    failures = []
    if actual["registers"] != expected["registers"]:
        failures.append("%s %s arguments: nsc %s, clang %s" % (level, label, actual["registers"],
                                                              expected["registers"]))
    actual_slots = slots(actual["stack_bytes"], layout)
    expected_slots = slots(expected["stack_bytes"], layout)
    if (actual_slots is None
            or actual_slots != expected_slots):
        failures.append("%s %s stack: nsc reads %s, clang %s, argument area %s" % (
            level, label, intervals(actual["stack_bytes"]), intervals(expected["stack_bytes"]), layout))
    register, width = result_of(reference, reference.functions[reference_name])
    actual_width = returned_register(program, program.functions[name], register) if register else 0
    if (register is None
            or actual_width != width):
        failures.append("%s %s result: nsc writes %s with %d bytes, clang %d" % (level, label, register,
                                                                                actual_width, width))
    return failures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nsc", required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--ar", required=True)
    parser.add_argument("--objdump", required=True)
    parser.add_argument("--stdlib", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--levels", nargs="+", default=["O0", "O1", "O2", "O3"])
    parser.add_argument("--probe", default=str(pathlib.Path(__file__).resolve().parent.parent / "sysv-zmm"))
    arguments = parser.parse_args()
    probe = pathlib.Path(arguments.probe)
    work = linux_test_support.fresh_directory(arguments.work)
    for source, output in (("zmmprobe.c", "zmmprobe.o"), ("zmmref.c", "zmmref.o")):
        code, text = linux_test_support.run([arguments.cc, "-O2", "-fno-pic", "-mavx512f",
                                             "-fno-optimize-sibling-calls", "-c", str(probe / source), "-o",
                                             str(work / output)])
        if code != 0:
            print(text)
            return 1
    code, text = linux_test_support.run([arguments.ar, "rcs", str(work / "libzmmprobe.a"), str(work / "zmmprobe.o")])
    if code != 0:
        print(text)
        return 1
    reference = disassemble(arguments.objdump, work / "zmmref.o")
    failures = []
    for level in arguments.levels:
        common = ["--library-reference-root", arguments.stdlib, "--no-error-log"]
        code, text = linux_test_support.run(
            [arguments.nsc, "--emit-project-oop-exe", str(probe / "ZmmProbe.nsproj"), "-" + level, "-o",
             str(work / ("probe-" + level)), "--link-lib", str(work / "libzmmprobe.a"),
             "--artifact-cache=" + str(work / "artifact-cache")] + common, timeout=1800)
        (work / ("build-" + level + ".log")).write_text(text)
        if code != 0:
            failures.append("%s link: %s" % (level, text[-1000:]))
            continue
        code, text = linux_test_support.run(
            [arguments.nsc, "--emit-project-oop-obj", str(probe / "ZmmProbe.nsproj"), "-" + level, "-o",
             str(work / ("probe-" + level + ".o"))] + common, timeout=1800)
        if code != 0:
            failures.append("%s object: %s" % (level, text[-1000:]))
            continue
        program = disassemble(arguments.objdump, work / ("probe-" + level + ".o"))
        level_failures = compare_level(level, program, reference)
        print("%s %s" % (level, "same registers and stack as clang" if not level_failures else "DIFFERENT"))
        failures.extend(level_failures)
    for failure in failures:
        print(failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
