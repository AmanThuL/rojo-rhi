#!/usr/bin/env python3
"""Check the bindings of SPIR-V modules of the sets lowering (ROJORHI_TARGET_SPIRV_SETS).

The lowering binds through set 0 (sampled images at binding 0, storage images at binding 1 and samplers at binding 2,
each a runtime array) and, where a fragment reads a color attachment of its pass, set 1 (a single non-arrayed,
single-sampled input attachment at binding 0 to 3 whose InputAttachmentIndex decoration equals its binding). A module
fails when a resource variable has another descriptor set or binding, or lacks one; when a variable at one of set 0's
bindings is no runtime array, or holds another kind of descriptor; when a variable in set 1 is anything other than such
an input attachment or has a missing or differing InputAttachmentIndex; when an access chain into one of set 0's arrays,
or a value taken from it on the way to an image instruction, lacks the NonUniform decoration, unless the array holds
multisample images, where it, or the chain's index, fails when it has the decoration; when an image instruction takes a
value the check cannot trace back to such a chain (other than an OpImageRead of an OpLoad from a set 1 input
attachment); when the module declares the descriptor heap or the untyped pointer capability; when it uses decoration
groups, which the check does not follow; or when it is malformed. Each failure names the file and, where one is known,
the variable.

The values followed are the chain, the OpLoad from it, the OpSampledImage built from that load, its OpImage, the
OpImageTexelPointer on the chain and any OpCopyObject of one of these. Any other route, such as OpPhi, OpSelect, a
function parameter or a local variable, fails rather than passes unchecked. An OpLoad and OpImageRead of a set 1 input
attachment are neither followed nor rejected.

The view index of `texture2DMS` and `texture2DMSArray` is dynamically uniform under this lowering, so their accesses are
the ones that carry no mark. The check sees a caller's mark only where the compiler carried it into the module.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if not __package__:  # run as a script: make `Tools` importable from the repository root
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from Tools import shader_library as library  # noqa: E402

OP_NAME = 5
OP_CAPABILITY = 17
OP_TYPE_IMAGE = 25
OP_TYPE_SAMPLER = 26
OP_TYPE_ARRAY = 28
OP_TYPE_RUNTIME_ARRAY = 29
OP_TYPE_POINTER = 32
OP_FUNCTION_PARAMETER = 55
OP_VARIABLE = 59
OP_IMAGE_TEXEL_POINTER = 60
OP_LOAD = 61
OP_COPY_OBJECT = 83
OP_SAMPLED_IMAGE = 86
OP_IMAGE_READ = 98
OP_IMAGE = 100
OP_SELECT = 169
# OpAccessChain, OpInBoundsAccessChain, OpPtrAccessChain and OpInBoundsPtrAccessChain.
OP_ACCESS_CHAINS = {65, 66, 67, 70}
DECORATION_BINDING = 33
DECORATION_DESCRIPTOR_SET = 34
DECORATION_INPUT_ATTACHMENT_INDEX = 43
DECORATION_NON_UNIFORM = 5300
STORAGE_CLASS_UNIFORM_CONSTANT = 0
# UniformConstant, Uniform and StorageBuffer: a variable of these is a descriptor and needs a set and a binding.
RESOURCE_STORAGE_CLASSES = {0, 2, 12}
DIM_SUBPASS_DATA = 6
# Buffer and SubpassData: an image of either is a texel buffer or an input attachment.
OTHER_IMAGE_DIMS = {5, 6}
IMAGE_KINDS = {1: "a sampled image", 2: "a storage image"}  # by OpTypeImage's Sampled operand
BINDING_KINDS = {0: "a sampled image", 1: "a storage image", 2: "a sampler"}
INPUT_ATTACHMENT_BINDINGS = {0, 1, 2, 3}
OTHER_KIND = "another descriptor"
MULTISAMPLE_RULE = (
    "under sets, the view index of texture2DMS and texture2DMSArray is dynamically uniform, and rojoRHI::nonUniform "
    "may not mark it"
)
FORBIDDEN_CAPABILITIES = {4473: "UntypedPointersKHR", 5128: "DescriptorHeapEXT"}
STORAGE_CLASS_IMAGE = 11  # of the pointer OpImageTexelPointer gives
# The image instructions and the position of their image operand, counted from the first word after the opcode: the
# samples, fetch, gathers and read (87 to 98), the write (99), OpImage (100), the queries (101 to 107), and the sparse
# samples, fetch, gathers and read (305 to 315 and 320).
IMAGE_OPERAND = {opcode: 2 for opcode in (*range(87, 99), *range(100, 108), *range(305, 316), 320)} | {99: 0}
# Named in a failure: what made a value the check does not follow. Each has its result as its second operand.
ROUTES = {
    OP_FUNCTION_PARAMETER: "OpFunctionParameter",
    library.OP_FUNCTION_CALL: "OpFunctionCall",
    OP_LOAD: "OpLoad",
    OP_SELECT: "OpSelect",
    library.OP_PHI: "OpPhi",
}
# The routes that could carry a texel pointer to an atomic instruction.
POINTER_ROUTES = {OP_FUNCTION_PARAMETER, library.OP_FUNCTION_CALL, OP_SELECT, library.OP_PHI}


def descriptor_kind(type_id: int, types: dict[int, tuple[int, list[int]]]) -> str:
    """The kind of descriptor a variable or array element of the type `type_id` holds."""
    opcode, operands = types.get(type_id, (0, []))
    if opcode == OP_TYPE_SAMPLER:
        return "a sampler"
    if opcode == OP_TYPE_IMAGE and operands[2] not in OTHER_IMAGE_DIMS:
        return IMAGE_KINDS.get(operands[6], OTHER_KIND)
    return OTHER_KIND


def problems(spirv: bytes) -> list[str]:
    """Why the module breaks the sets lowering's bindings, one line each; empty when it does not."""
    found: list[str] = []
    names: dict[int, str] = {}
    sets: dict[int, int] = {}
    bindings: dict[int, int] = {}
    input_indices: dict[int, int] = {}
    non_uniform: set[int] = set()
    types: dict[int, tuple[int, list[int]]] = {}
    variables: list[tuple[int, int, int]] = []  # id, pointer type, storage class
    instructions = list(library.instructions(library.read_words(spirv)))
    for at, opcode, operands in instructions:
        if opcode == OP_CAPABILITY and operands[0] in FORBIDDEN_CAPABILITIES:
            found.append(f"declares the capability {FORBIDDEN_CAPABILITIES[operands[0]]}")
        elif opcode == OP_NAME:
            names[operands[0]] = library.decode_name(operands[1:], at)
        elif opcode == library.OP_DECORATE:
            if operands[1] == DECORATION_DESCRIPTOR_SET:
                sets[operands[0]] = operands[2]
            elif operands[1] == DECORATION_BINDING:
                bindings[operands[0]] = operands[2]
            elif operands[1] == DECORATION_INPUT_ATTACHMENT_INDEX:
                input_indices[operands[0]] = operands[2]
            elif operands[1] == DECORATION_NON_UNIFORM:
                non_uniform.add(operands[0])
        elif opcode in (library.OP_GROUP_DECORATE, library.OP_GROUP_MEMBER_DECORATE):
            return [*found, "uses decoration groups, which the check does not follow"]
        elif opcode in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_POINTER):
            types[operands[0]] = (opcode, operands)
        elif opcode == OP_VARIABLE:
            variables.append((operands[1], operands[0], operands[2]))

    def name(variable: int) -> str:
        return names.get(variable) or f"%{variable}"

    arrays: dict[int, int] = {}  # a descriptor variable, or a copy of its pointer, to the variable
    multisample: set[int] = set()  # the variables whose array holds multisample images
    input_attachments: set[int] = set()  # set 1 input attachment variables, excluded from NonUniform tracking
    for variable, pointer, storage in variables:
        if (
            storage not in RESOURCE_STORAGE_CLASSES
            and variable not in sets
            and variable not in bindings
            and variable not in input_indices
        ):
            continue
        descriptor_set, binding = sets.get(variable), bindings.get(variable)
        if descriptor_set == 1:
            if binding not in INPUT_ATTACHMENT_BINDINGS:
                found.append(
                    f"variable '{name(variable)}' has descriptor set 1 and binding {binding}; set 1 has bindings 0 to 3"
                )
                continue
            if storage != STORAGE_CLASS_UNIFORM_CONSTANT:
                found.append(
                    f"variable '{name(variable)}' at descriptor set 1, binding {binding} has storage class {storage}, "
                    "not UniformConstant"
                )
                continue
            opcode, operands = types.get(types[pointer][1][2], (0, []))
            if opcode != OP_TYPE_IMAGE or operands[2] != DIM_SUBPASS_DATA or operands[6] != 2:
                found.append(
                    f"variable '{name(variable)}' at descriptor set 1, binding {binding} is not an input attachment"
                )
                continue
            if operands[4] != 0:
                found.append(
                    f"variable '{name(variable)}' at descriptor set 1, binding {binding} is an arrayed input attachment"
                )
                continue
            if operands[5] != 0:
                found.append(
                    f"variable '{name(variable)}' at descriptor set 1, binding {binding} is a multisampled input "
                    "attachment"
                )
                continue
            attachment_index = input_indices.get(variable)
            if attachment_index != binding:
                found.append(
                    f"variable '{name(variable)}' at descriptor set 1, binding {binding} has InputAttachmentIndex "
                    f"{attachment_index}, not {binding}"
                )
                continue
            input_attachments.add(variable)
            continue
        arrays[variable] = variable
        if descriptor_set != 0 or binding not in BINDING_KINDS:
            found.append(
                f"variable '{name(variable)}' has descriptor set {descriptor_set} and binding {binding}; the sets "
                "lowering has set 0, bindings 0, 1 and 2, and set 1, bindings 0 to 3"
            )
            continue
        opcode, operands = types.get(types[pointer][1][2], (0, []))
        if opcode != OP_TYPE_RUNTIME_ARRAY:
            found.append(f"variable '{name(variable)}' at binding {binding} is not a runtime array of descriptors")
            continue
        element, shape = types.get(operands[1], (0, []))
        if element == OP_TYPE_IMAGE and shape[5] == 1:  # OpTypeImage's MS operand
            multisample.add(variable)
        kind = descriptor_kind(operands[1], types)
        if kind != BINDING_KINDS[binding]:
            found.append(
                f"variable '{name(variable)}' at binding {binding} holds {kind}, not {BINDING_KINDS[binding]}"
            )

    # What the check follows, each to the variable it came from: the pointers into the arrays, the images, samplers and
    # sampled images read through them, and the texel pointers.
    pointers: dict[int, int] = {}
    values: dict[int, int] = {}
    texels: dict[int, int] = {}
    input_loads: set[int] = set()
    routes: dict[int, str] = {}

    def marked(variable: int, what: str) -> None:
        found.append(f"variable '{name(variable)}': the {what} is decorated NonUniform; {MULTISAMPLE_RULE}")

    def follow(into: dict[int, int], result: int, variable: int, what: str) -> None:
        into[result] = variable
        if variable in multisample:
            if result in non_uniform:
                marked(variable, f"{what} %{result}")
        elif result not in non_uniform:
            found.append(f"variable '{name(variable)}': the {what} %{result} is not decorated NonUniform")

    def untraced(taker: str, operand: int) -> None:
        route = routes.get(operand, "an instruction")
        found.append(f"{taker} takes %{operand} from {route}, a route the check does not follow")

    # One pass, in the file's order: an image instruction that takes a value defined later in the file fails.
    for _, opcode, operands in instructions:
        if opcode in ROUTES:
            routes[operands[1]] = ROUTES[opcode]
        pointee = types.get(operands[0]) if opcode in POINTER_ROUTES else None
        if pointee and pointee[0] == OP_TYPE_POINTER and pointee[1][1] == STORAGE_CLASS_IMAGE:
            route = ROUTES[opcode]
            found.append(f"a texel pointer %{operands[1]} comes from {route}, a route the check does not follow")

        if opcode in OP_ACCESS_CHAINS and operands[2] in arrays:
            if arrays[operands[2]] in multisample:
                for index in non_uniform.intersection(operands[3:]):
                    marked(arrays[operands[2]], f"index %{index}")
            follow(pointers, operands[1], arrays[operands[2]], "access chain result")
        elif opcode == OP_LOAD and operands[2] in pointers:
            follow(values, operands[1], pointers[operands[2]], "OpLoad result")
        elif opcode == OP_LOAD and operands[2] in input_attachments:
            input_loads.add(operands[1])
        elif opcode == OP_COPY_OBJECT:
            source, result = operands[2], operands[1]
            if source in arrays:
                arrays[result] = arrays[source]
                if arrays[source] in multisample and result in non_uniform:
                    marked(arrays[source], f"OpCopyObject result %{result}")
            for followed in (pointers, values, texels):
                if source in followed:
                    follow(followed, result, followed[source], "OpCopyObject result")
            if source in input_attachments:
                input_attachments.add(result)
            if source in input_loads:
                input_loads.add(result)
            if source in routes:
                routes[result] = routes[source]
        elif opcode == OP_SAMPLED_IMAGE:
            image, sampler = operands[2], operands[3]
            for operand in (image, sampler):
                if operand not in values:
                    untraced(f"OpSampledImage %{operands[1]}", operand)
            variable = values.get(image, values.get(sampler))
            if variable is not None:
                follow(values, operands[1], variable, "OpSampledImage result")
        elif opcode == OP_IMAGE_TEXEL_POINTER:
            if operands[2] in pointers:
                follow(texels, operands[1], pointers[operands[2]], "OpImageTexelPointer result")
            else:
                untraced(f"OpImageTexelPointer %{operands[1]}", operands[2])
        elif opcode in IMAGE_OPERAND:
            operand = operands[IMAGE_OPERAND[opcode]]
            if opcode == OP_IMAGE_READ and operand in input_loads:
                continue
            if operand not in values:
                untraced(f"the image instruction of opcode {opcode}", operand)
            elif opcode == OP_IMAGE:
                follow(values, operands[1], values[operand], "OpImage result")
    return found


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("modules", nargs="+", type=Path, metavar="SPV", help="SPIR-V module of the sets lowering")
    args = parser.parse_args(argv)
    status = 0
    for path in args.modules:
        try:
            found = problems(path.read_bytes())
        except (library.LibraryError, OSError) as error:
            found = [str(error)]
        except (IndexError, KeyError):
            found = ["is malformed: an instruction lacks an operand or names a type the module does not declare"]
        for problem in found:
            print(f"check_spirv_sets: {path}: {problem}", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
