"""Weapon and glove finishes for replayed models.

The recording stores, for each skinned weapon or glove, its item definition, paint kit, pattern seed
and wear. The game does not ship a finished texture for a skin. It paints one at run time: the paint
kit names a composite recipe (.vcompmat), the recipe gathers values from the weapon's material, the
paint's material and the item, and then runs the paint shader once for color and once for roughness
and metalness. This module repeats those steps with the installed game's own files:

1. Look the paint kit up in scripts/items/items_game.txt.
2. Read its recipe and run the recipe's steps (containers, random rolls from the seed, key copies).
3. Decompile the paint shader variant the recipe selects and evaluate it for every texel.
4. Save the two textures and plug them into a copy of the weapon's material.

Nothing here knows a paint style. The shader source, the parameter defaults and the recipe all come
from the game, so a style works when every statement and function its shader uses is implemented
below. Anything else raises Unsupported and the model keeps its plain material.

Stickers, charms, name tags and StatTrak are drawn afterwards by blender_take_items.py.
Not rebuilt: the pearlescent and glitter lighting terms, and a paint's own normal map.
"""

import hashlib
import json
import math
from pathlib import Path
import re
import struct
import subprocess
from tempfile import TemporaryDirectory
import zlib

import numpy as np

DEFAULT_SIZE = 2048
STRIP_ROWS = 128


class Unsupported(ValueError):
    """The finish needs something that is not rebuilt. The model keeps its plain material."""


def why(reason):
    """A note's reason. An unexpected error needs its type: a KeyError's text is only the key."""
    return str(reason) if isinstance(reason, Unsupported) else f"{type(reason).__name__}: {reason}"


# ---------------------------------------------------------------------------------------------
# Game text formats
# ---------------------------------------------------------------------------------------------

_KV3_TOKEN = re.compile(
    r'\s*(?:<!--.*?-->\s*)*(?:([{}\[\]=,])|"""(.*?)"""|(?:[A-Za-z_]\w*:)?"((?:[^"\\]|\\.)*)"'
    r'|(#\[[^\]]*\]|[^\s{}\[\]=,"]+))', re.S)


def parse_kv3(text):
    """Read the text form of KeyValues3 into dictionaries, lists, strings and numbers."""
    position = 0

    def token():
        nonlocal position
        match = _KV3_TOKEN.match(text, position)
        if not match:
            raise ValueError("Unexpected end of a KeyValues3 document.")
        position = match.end()
        return match

    def value(match):
        if match.group(1) == '{':
            result = {}
            while True:
                key = token()
                if key.group(1) == '}':
                    return result
                name = key.group(3) if key.group(3) is not None else key.group(4)
                if name is None or token().group(1) != '=':
                    raise ValueError("Malformed KeyValues3 object.")
                result[name] = value(token())
        if match.group(1) == '[':
            result = []
            while True:
                item = token()
                if item.group(1) == ']':
                    return result
                if item.group(1) != ',':
                    result.append(value(item))
        # A triple-quoted string, such as a model's embedded key values, is taken as it is.
        if match.group(2) is not None:
            return match.group(2)
        if match.group(3) is not None:
            return re.sub(r'\\(.)', lambda escaped: {'n': '\n', 't': '\t'}.get(escaped.group(1), escaped.group(1)),
                          match.group(3))
        word = match.group(4)
        if word is None:
            raise ValueError("Malformed KeyValues3 value.")
        if word in ('true', 'false'):
            return word == 'true'
        if word == 'null':
            return None
        try:
            return int(word)
        except ValueError:
            try:
                return float(word)
            except ValueError:
                return word

    return value(token())


def find_paint_kit(items_game, kit):
    """Return the fields of a paint kit from items_game.txt, or None. The file has many paint_kits sections."""
    text = items_game.replace('\r\n', '\n')
    for section in re.finditer(r'^\t"paint_kits"\n\t\{\n(.*?)^\t\}', text, re.M | re.S):
        entry = re.search(r'^\t\t"%d"\n\t\t\{\n(.*?)^\t\t\}' % int(kit), section.group(1), re.M | re.S)
        if entry:
            return dict(re.findall(r'^\t\t\t"([^"]+)"\t+"([^"]*)"', entry.group(1), re.M))
    return None


class Material:
    """The values of a compiled material, read from its DATA block."""

    def __init__(self, data):
        self.name = data.get("m_materialName", "")
        self.shader = data.get("m_shaderName", "")
        self.values = {}
        for entry in data.get("m_intParams", []):
            self.values[entry["m_name"]] = int(entry["m_nValue"])
        for entry in data.get("m_floatParams", []):
            self.values[entry["m_name"]] = float(entry["m_flValue"])
        for entry in data.get("m_vectorParams", []):
            self.values[entry["m_name"]] = tuple(float(component) for component in entry["m_value"])
        for entry in data.get("m_textureParams", []):
            self.values[entry["m_name"]] = str(entry["m_pValue"])
        self.attributes = {entry["m_name"]: entry["m_flValue"] for entry in data.get("m_floatAttributes", [])}
        self.attributes.update((entry["m_name"], entry["m_nValue"]) for entry in data.get("m_intAttributes", []))
        self.attributes.update((entry["m_name"], entry.get("m_value")) for entry in data.get("m_stringAttributes", []))


# ---------------------------------------------------------------------------------------------
# The seed
# ---------------------------------------------------------------------------------------------

class UniformRandomStream:
    """Valve's uniform random stream, which earlier Counter-Strike used to place a pattern from its seed."""

    TABLE = 32
    MODULUS = 2147483647

    def __init__(self, seed):
        self.state = seed if seed < 0 else -seed
        self.last = 0
        self.table = [0] * self.TABLE

    def _step(self):
        quotient = self.state // 127773
        self.state = 16807 * (self.state - quotient * 127773) - 2836 * quotient
        if self.state < 0:
            self.state += self.MODULUS

    def number(self):
        if self.state <= 0 or not self.last:
            self.state = 1 if -self.state < 1 else -self.state
            for index in range(self.TABLE + 7, -1, -1):
                self._step()
                if index < self.TABLE:
                    self.table[index] = self.state
            self.last = self.table[0]
        self._step()
        index = self.last // (1 + (self.MODULUS - 1) // self.TABLE)
        self.last = self.table[index]
        self.table[index] = self.state
        return self.last

    def uniform(self, low, high):
        fraction = min(self.number() / self.MODULUS, 1.0 - 1.2e-7)
        return fraction * (high - low) + low


# ---------------------------------------------------------------------------------------------
# Composite recipes
# ---------------------------------------------------------------------------------------------

def _procedures(document):
    points = document.get("m_Points") or [{}]
    return points[0].get("m_vecCompositeMaterialAssemblyProcedures") or []


def load_recipe(resource, read_document):
    """Merge a recipe with the recipes it includes: later containers and variables replace earlier ones."""
    procedures = _procedures(read_document(resource))
    if len(procedures) != 1:
        raise Unsupported(f"{resource} holds {len(procedures)} procedures.")
    own = procedures[0]
    merged = {"filters": [], "containers": {}, "mutators": []}
    for included in own.get("m_vecCompMatIncludes") or []:
        base = load_recipe(included, read_document)
        merged["filters"] += base["filters"]
        merged["mutators"] += base["mutators"]
        for alias, container in base["containers"].items():
            merged["containers"][alias] = container
    merged["filters"] += own.get("m_vecMatchFilters") or []
    merged["mutators"] += own.get("m_vecPropertyMutators") or []
    for container in own.get("m_vecCompositeInputContainers") or []:
        alias = container.get("m_strAlias", "")
        earlier = merged["containers"].get(alias)
        loose = "CONTAINER_SOURCE_TYPE_LOOSE_VARIABLES"
        if earlier and earlier.get("m_nCompositeMaterialInputContainerSourceType") == loose \
                and container.get("m_nCompositeMaterialInputContainerSourceType") == loose:
            variables = {variable["m_strName"]: variable for variable in earlier.get("m_vecLooseVariables") or []}
            variables.update((variable["m_strName"], variable) for variable in container.get("m_vecLooseVariables") or [])
            container = dict(container, m_vecLooseVariables=list(variables.values()))
        merged["containers"][alias] = container
    return merged


def _loose_value(variable):
    kind = variable.get("m_nVariableType", "")
    if kind == "LOOSE_VARIABLE_TYPE_BOOLEAN":
        return 1 if variable.get("m_bValueBoolean") else 0
    if kind.startswith("LOOSE_VARIABLE_TYPE_INTEGER"):
        return int(variable.get("m_nValueIntX", 0))
    if kind == "LOOSE_VARIABLE_TYPE_FLOAT1":
        return float(variable.get("m_flValueFloatX", 0.0))
    if kind.startswith("LOOSE_VARIABLE_TYPE_FLOAT"):
        return tuple(float(variable.get("m_flValueFloat" + axis, 0.0)) for axis in "XYZW"[:int(kind[-1])])
    if kind.startswith("LOOSE_VARIABLE_TYPE_COLOR"):
        color = [component / 255.0 for component in variable.get("m_cValueColor4") or [255, 255, 255]]
        return tuple((color + [1.0] * 4)[:4])
    if kind == "LOOSE_VARIABLE_TYPE_RESOURCE_TEXTURE":
        return str(variable.get("m_strTextureRuntimeResourcePath", ""))
    return None


def _bounds(variable, axis):
    if not variable.get("m_bHasFloatBounds"):
        return None
    return (float(variable.get(f"m_flValueFloat{axis}_Min", 0.0)), float(variable.get(f"m_flValueFloat{axis}_Max", 0.0)))


def _same_value(value, text):
    if value is None:
        return False
    if isinstance(value, (bool, int, float)):
        wanted = {"true": 1.0, "false": 0.0}.get(text.strip().lower())
        try:
            return float(value) == (float(text) if wanted is None else wanted)
        except ValueError:
            return False
    return str(value) == text


def run_recipe(recipe, target, read_material, seed, wear):
    """Run a recipe for one weapon material. Returns the generated texture jobs and the copied properties.

    A job is the full set of values the paint shader runs with: {"material": name, "values": {...}}.
    Returns None when the recipe does not apply to this material.
    """
    for rule in recipe["filters"]:
        kind = rule.get("m_nCompositeMaterialMatchFilterType")
        if kind == "MATCH_FILTER_MATERIAL_ATTRIBUTE_EXISTS":
            passed = rule.get("m_strMatchFilter") in target.attributes
        elif kind == "MATCH_FILTER_MATERIAL_NAME_SUBSTR":
            passed = rule.get("m_strMatchFilter", "") in target.name
        else:
            raise Unsupported(f"match filter {kind}")
        if passed != rule.get("m_bPassWhenTrue", True):
            return None

    containers, variables, sources = {}, {}, {}
    for alias, container in recipe["containers"].items():
        kind = container.get("m_nCompositeMaterialInputContainerSourceType")
        if kind in ("CONTAINER_SOURCE_TYPE_TARGET_MATERIAL", "CONTAINER_SOURCE_TYPE_TARGET_INSTANCE_MATERIAL"):
            containers[alias], sources[alias] = dict(target.values), target.name
        elif kind == "CONTAINER_SOURCE_TYPE_MATERIAL_FROM_TARGET_ATTR":
            attribute = target.attributes.get(container.get("m_strAttrName"))
            if not attribute:
                return None
            material = read_material(attribute)
            containers[alias], sources[alias] = dict(material.values), material.name
        elif kind == "CONTAINER_SOURCE_TYPE_SPECIFIC_MATERIAL":
            material = read_material(container.get("m_strSpecificContainerMaterial"))
            containers[alias], sources[alias] = dict(material.values), material.name
        elif kind == "CONTAINER_SOURCE_TYPE_LOOSE_VARIABLES":
            variables[alias] = {variable["m_strName"]: variable for variable in container.get("m_vecLooseVariables") or []}
            containers[alias] = {name: _loose_value(variable) for name, variable in variables[alias].items()}
        elif kind == "CONTAINER_SOURCE_TYPE_VARIABLE_FROM_TARGET_ATTR":
            name = container.get("m_strAttrNameForVar")
            containers[alias] = {name: target.attributes.get(name)}
        else:
            raise Unsupported(f"container source {kind}")
    for values in containers.values():
        if "g_nRandomSeed" in values:
            values["g_nRandomSeed"] = int(seed)
        if "g_flWearAmount" in values:
            values["g_flWearAmount"] = float(wear)

    def passes(step):
        for condition in step.get("m_vecConditions") or []:
            kind = condition.get("m_nMutatorCondition")
            values = containers.get(condition.get("m_strMutatorConditionContainerName"), {})
            name = condition.get("m_strMutatorConditionContainerVarName")
            if kind == "COMP_MAT_MUTATOR_CONDITION_INPUT_CONTAINER_VALUE_EXISTS":
                passed = values.get(name) is not None
            elif kind == "COMP_MAT_MUTATOR_CONDITION_INPUT_CONTAINER_VALUE_EQUALS":
                passed = _same_value(values.get(name), str(condition.get("m_strMutatorConditionContainerVarValue", "")))
            else:
                raise Unsupported(f"condition {kind}")
            if passed != condition.get("m_bPassWhenTrue", True):
                return False
        return True

    def roll(step):
        alias, _, name = step.get("m_strRandomRollInputVars_SeedInputVar", "").partition('.')
        if name != "g_nRandomSeed":
            # Only the item's pattern seed is recorded. How the game derives a second seed (a right glove's)
            # is not known, so that placement is left where the paint material puts it and reported.
            unrolled.append(name)
            return
        stream = UniformRandomStream(int(containers.get(alias, {}).get(name) or 0))
        for entry in step.get("m_vecRandomRollInputVars_InputVarsToRoll") or []:
            alias, name, components = (entry.split('.') + ["x"])[:3]
            variable = variables.get(alias, {}).get(name)
            if variable is None:
                continue
            current = containers[alias][name]
            rolled = list(current) if isinstance(current, tuple) else [current]
            for axis in components.upper():
                limits = _bounds(variable, axis)
                if limits is not None and "XYZW".index(axis) < len(rolled):
                    rolled["XYZW".index(axis)] = stream.uniform(*limits)
            containers[alias][name] = tuple(rolled) if isinstance(current, tuple) else rolled[0]

    def copy_property(step, destination):
        value = containers.get(step.get("m_strCopyProperty_InputContainerSrc"), {}).get(
            step.get("m_strCopyProperty_InputContainerProperty"))
        if value is not None:
            # "container.name" writes into an input container instead of the result.
            alias, dot, name = step.get("m_strCopyProperty_TargetProperty", "").partition('.')
            if dot and alias in containers:
                containers[alias][name] = value
            else:
                destination[step.get("m_strCopyProperty_TargetProperty")] = value

    result, jobs, unrolled = {}, {}, []

    def run(steps):
        nonlocal result
        for step in steps:
            if not passes(step):
                continue
            kind = step.get("m_nMutatorCommandType")
            if kind == "COMP_MAT_PROPERTY_MUTATOR_CONDITIONAL_MUTATORS":
                run(step.get("m_vecConditionalMutators") or [])
            elif kind == "COMP_MAT_PROPERTY_MUTATOR_RANDOM_ROLL_INPUT_VARIABLES":
                roll(step)
            elif kind == "COMP_MAT_PROPERTY_MUTATOR_INIT":
                result = dict(containers.get(step.get("m_strInitWith_Container"), {}))
            elif kind == "COMP_MAT_PROPERTY_MUTATOR_COPY_PROPERTY":
                copy_property(step, result)
            elif kind == "COMP_MAT_PROPERTY_MUTATOR_SET_VALUE":
                variable = step.get("m_nSetValue_Value") or {}
                result[variable.get("m_strName")] = _loose_value(variable)
            elif kind == "COMP_MAT_PROPERTY_MUTATOR_GENERATE_TEXTURE":
                initial = step.get("m_strGenerateTexture_InitialContainer")
                values = dict(containers.get(initial, {}))
                for instruction in step.get("m_vecTexGenInstructions") or []:
                    if not passes(instruction):
                        continue
                    command = instruction.get("m_nMutatorCommandType")
                    if command == "COMP_MAT_PROPERTY_MUTATOR_COPY_MATCHING_KEYS":
                        source = containers.get(instruction.get("m_strCopyMatchingKeys_InputContainerSrc"), {})
                        values.update((name, value) for name, value in source.items() if value is not None)
                    elif command == "COMP_MAT_PROPERTY_MUTATOR_COPY_PROPERTY":
                        copy_property(instruction, values)
                    elif command == "COMP_MAT_PROPERTY_MUTATOR_SET_VALUE":
                        variable = instruction.get("m_nSetValue_Value") or {}
                        values[variable.get("m_strName")] = _loose_value(variable)
                    else:
                        raise Unsupported(f"texture step {command}")
                target_name = step.get("m_strGenerateTexture_TargetParam")
                jobs[target_name] = {"material": sources.get(initial), "values": values}
            else:
                raise Unsupported(f"recipe step {kind}")

    run(recipe["mutators"])
    return {"jobs": jobs, "properties": result, "unrolled": unrolled}


# ---------------------------------------------------------------------------------------------
# Shader parameters (the reconstructed .vfx)
# ---------------------------------------------------------------------------------------------

class ShaderParameters:
    """Parameter declarations of a shader. A parameter can have one declaration per shader variant."""

    DECLARATION = re.compile(r'(?:bool|int|float[234]?|float4x4|Texture2D) (\w+) <(.*)$')

    def __init__(self, text):
        # The vertex and pixel stages declare their parameters apart, and a formula can differ between them.
        # The paint is computed in the pixel stage, so its declaration wins where both have one.
        self.entries, self.pixel = {}, {}
        condition, pending, stage = None, None, None

        def add(name, choice, body):
            self.entries.setdefault(name, []).append((choice, body))
            if stage == "PS":
                self.pixel.setdefault(name, []).append((choice, body))

        for line in text.splitlines():
            stripped = line.strip()
            if line in ("VS", "PS", "COMMON", "FEATURES", "MODES", "HEADER"):
                stage = line
            if pending is not None:
                pending[1] += ' ' + stripped
                if stripped.endswith('>;'):
                    add(pending[0], pending[2], pending[1])
                    pending = None
                continue
            block = re.match(r'#if \((\w+) == (\d+)\)', stripped)
            if block:
                condition = (block.group(1), int(block.group(2)))
            elif stripped.startswith('#endif'):
                condition = None
            else:
                declared = self.DECLARATION.match(stripped)
                if declared:
                    if stripped.endswith('>;'):
                        add(declared.group(1), condition, declared.group(2))
                    else:
                        pending = [declared.group(1), declared.group(2), condition]

    def declaration(self, name, combos):
        """The declaration a variant uses, or None when the shader does not declare the parameter."""
        options = self.pixel.get(name) or self.entries.get(name) or []
        matching = list(dict.fromkeys(body for condition, body in options
                                      if condition and combos.get(condition[0], 0) == condition[1]))
        if len(matching) == 1:
            return matching[0]
        if matching:
            raise Unsupported(f"shader parameter {name} has several declarations for this variant")
        free = list(dict.fromkeys(body for condition, body in options))
        # A declaration tied to another variant is not this one's, as long as that leaves a choice.
        for combo in dict.fromkeys(condition[0] for condition, _ in options if condition):
            claimed = {body for condition, body in options if condition and condition[0] == combo}
            remaining = [body for body in free if body not in claimed]
            if remaining:
                free = remaining
        if len(free) > 1:
            raise Unsupported(f"shader parameter {name} has several declarations for this variant")
        return free[0] if free else None

    def default(self, name, combos):
        body = self.declaration(name, combos)
        found = re.search(r'Default\d?\(([^)]*)\)', body or "")
        if not found:
            return None
        return tuple(float(component) for component in found.group(1).split(','))

    def expression(self, name, combos):
        body = self.declaration(name, combos) or ""
        start = body.find("Expression(")
        if start < 0:
            return None
        start += len("Expression(")
        depth = 1
        for end in range(start, len(body)):
            depth += {'(': 1, ')': -1}.get(body[end], 0)
            if not depth:
                return body[start:end].strip()
        raise Unsupported(f"shader expression for {name}")

    def reads_srgb(self, name, combos):
        return 'SrgbRead(true)' in (self.declaration(name, combos) or "")


def srgb_to_linear(value):
    value = np.asarray(value, dtype=np.float32)
    return np.where(value <= 0.04045, value / 12.92, np.power((np.maximum(value, 0.0) + 0.055) / 1.055, 2.4))


def linear_to_srgb(value):
    value = np.clip(np.nan_to_num(np.asarray(value, dtype=np.float32)), 0.0, 1.0)
    return np.where(value <= 0.0031308, value * 12.92, 1.055 * np.power(value, 1.0 / 2.4) - 0.055)


def texcoord_transform(rotation, scale, offset, row):
    """One row of a g_v*TexCoordXform parameter, as the shader's own expression computes it."""
    v0 = math.floor((rotation + 0.005) * 100) / 100
    v1 = math.floor((scale + 0.005) * 100) / 100
    v2 = math.floor((offset + 0.005) * 100) / 100
    v3 = v0 * 3.1415927 / 180
    v4, v5 = math.cos(v3), math.sin(v3)
    v6 = 0.5 / (v1 if v1 != 0 else 1)
    v7, v8 = math.cos(-v3), math.sin(-v3)
    v9 = v6 * v7 - v6 * v8
    v10 = v9 * v8 + v6 * v7
    if row == 0:
        return (v4 * v1, -v5 * v1, 0.0, v1 * v4 * v9 + v1 * -v5 * v10 + (v2 - 0.5))
    return (v5 * v1, v4 * v1, 0.0, v1 * v5 * v9 + v1 * v4 * v10 + (v2 - 0.5))


def _levels(low, middle, high):
    return (-low, -1.4427 * math.log(max(0.0001, 1 - middle)), 2 - high)


class Uniforms:
    """Resolves the values a shader variant reads from its constant buffer."""

    TRANSFORM = re.compile(r'g_v(Pattern|Wear|Grunge|Overlay)TexCoordXform(Halftone[ABC])?([01])')

    def __init__(self, values, parameters, combos):
        self.values, self.parameters, self.combos = values, parameters, combos

    def number(self, name, fallback=0.0):
        value = self.values.get(name)
        if value is None:
            default = self.parameters.default(name, self.combos)
            return default[0] if default else fallback
        return float(value[0] if isinstance(value, tuple) else value)

    def vector(self, name):
        value = self.values.get(name)
        if value is None:
            value = self.parameters.default(name, self.combos) or ()
        value = value if isinstance(value, tuple) else (float(value),)
        return tuple(value) + (0.0,) * (4 - len(value))

    def get(self, name):
        transform = self.TRANSFORM.fullmatch(name)
        if transform:
            kind, halftone, row = transform.group(1), transform.group(2), int(transform.group(3))
            rotation = self.number(f"g_fl{kind}TexCoordRotation")
            if halftone:
                rotation += self.number("g_flHalftoneRotationOffset" + halftone[-1])
            # Each paint style scales its pattern by one of two weapon measures. The declaration says which.
            declared = self.parameters.declaration(f"g_vPatternTexCoordXform{row}", self.combos) or ""
            if "g_flWeaponLength1/36" in declared:
                size = self.number("g_flWeaponLength1", 36.0) / 36
            elif "g_flUvScale1" in declared:
                size = self.number("g_flUvScale1", 1.0)
            else:
                size = None    # Not a weapon paint: the declaration's own formula is run below.
            if size is not None:
                if self.number("g_bIgnoreWeaponSizeScale"):
                    size = 1.0
                scale = self.number(f"g_fl{kind}TexCoordScale", 1.0) * size
                return np.array(texcoord_transform(rotation, scale, self.vector(f"g_v{kind}TexCoordOffset")[row], row),
                                dtype=np.float32)
        if name == "g_vViewport":
            return np.array((0.0, 0.0, 1.0, 1.0), dtype=np.float32)
        expression = self.parameters.expression(name, self.combos)
        if expression is None:
            value = self.values.get(name)
            if value is None:
                value = self.parameters.default(name, self.combos) or 0.0
            if isinstance(value, tuple):
                return np.array(tuple(value) + (0.0,) * (4 - len(value)), dtype=np.float32)
            return value
        if expression == "SrgbGammaToLinear(this)":
            return srgb_to_linear(self.vector(name))
        if expression == "1-this":
            value = self.values.get(name, 0.0)
            return 1.0 - np.array(self.vector(name), dtype=np.float32) if isinstance(value, tuple) else 1.0 - self.number(name)
        if re.fullmatch(r'F_\w+', expression):
            return int(self.values.get(expression) or 0)
        if expression == "64-1":
            return 63.0
        if expression == "this || g_bOverlayUsesUniqueUVs":
            return int(bool(self.number(name) or self.number("g_bOverlayUsesUniqueUVs")))
        levels = re.fullmatch(r'float3\(-float3\(([^)]*)\)\.x,.*', expression)
        if levels:
            return np.array(_levels(*(float(component) for component in levels.group(1).split(','))) + (0.0,),
                            dtype=np.float32)
        if expression.startswith("float3(-this.x,-1.4427*log(max(.0001,1-this.y)),2-this.z)"):
            return np.array(_levels(*self.vector(name)[:3]) + (0.0,), dtype=np.float32)
        if expression == "float3(g_bBiasSpray ? 1 : 0,g_vSprayBlend.x,g_vSprayBlend.y)":
            blend = self.vector("g_vSprayBlend")
            return np.array((1.0 if self.number("g_bBiasSpray") else 0.0, blend[0], blend[1], 0.0), dtype=np.float32)
        return self.formula(name, expression)

    def raw(self, name):
        """A parameter as the material stores it, before any formula."""
        value = self.values.get(name)
        if value is None:
            value = self.parameters.default(name, self.combos)
            if value is None:
                return 0.0
            value = value if len(value) > 1 else value[0]
        if isinstance(value, tuple):
            return np.array(tuple(value) + (0.0,) * (4 - len(value)), dtype=np.float32)
        if isinstance(value, str):
            raise Unsupported(f"shader expression reads the texture {name}")
        return value

    def formula(self, name, expression):
        """Run a parameter's formula: `v0 = ...; v1 = ...; result`, written in the shader's own small language."""
        local = {}

        def evaluate(node):
            kind = node[0]
            if kind == 'num':
                return node[1]
            if kind == 'name':
                if node[1] in local:
                    return local[node[1]]
                return self.raw(name if node[1] == 'this' else node[1])
            if kind == 'member':
                return np.asarray(evaluate(node[1])).reshape(-1)[[_COMPONENTS[component] for component in node[2]]]
            if kind == 'call':
                function = _FORMULA_FUNCTIONS.get(node[1]) or _FUNCTIONS.get(node[1])
                if function is None or node[1] in ("texture", "textureLod", "sampler2D"):
                    raise Unsupported(f"shader expression for {name} calls {node[1]}")
                return function(*(evaluate(argument) for argument in node[2]))
            if kind == 'unary':
                value = evaluate(node[2])
                return (not np.any(value)) if node[1] == '!' else (-value if node[1] == '-' else value)
            if kind == 'ternary':
                return evaluate(node[2]) if np.any(evaluate(node[1])) else evaluate(node[3])
            if kind == 'binary':
                first, second = evaluate(node[2]), evaluate(node[3])
                if node[1] in ('&&', '||'):
                    return (np.any(first) and np.any(second)) if node[1] == '&&' else (np.any(first) or np.any(second))
                return _OPERATORS[node[1]](first, second)
            raise Unsupported(f"shader expression for {name}: {expression[:60]}")

        steps = [step.strip() for step in expression.split(';') if step.strip()]
        try:
            for step in steps[:-1]:
                target, assigned = re.fullmatch(r'(v\d+)\s*=(?!=)\s*(.*)', step, re.S).groups()
                local[target] = evaluate(parse_expression(re.sub(r'\bfloat([234])\(', r'vec\1(', assigned)))
            value = evaluate(parse_expression(re.sub(r'\bfloat([234])\(', r'vec\1(', steps[-1])))
        except (AttributeError, IndexError):
            raise Unsupported(f"shader expression for {name}: {expression[:60]}") from None
        if isinstance(value, np.ndarray):
            value = value.reshape(-1).astype(np.float32)
            return value if len(value) > 1 else float(value[0])
        return int(value) if isinstance(value, (bool, np.bool_)) else value


# ---------------------------------------------------------------------------------------------
# A small evaluator for the decompiled shader (GLSL as SPIRV-Cross prints it)
# ---------------------------------------------------------------------------------------------

_GLSL_TOKEN = re.compile(r'\s*(?:(\d+\.\d*(?:[eE][-+]?\d+)?|\.\d+(?:[eE][-+]?\d+)?|\d+[eE][-+]?\d+)|(\d+)u?|([A-Za-z_]\w*)'
                         r'|(&&|\|\||[=!<>]=|[-+*/%<>!?:(),.\[\]]))')
_BINARY = [('||',), ('&&',), ('==', '!='), ('<', '>', '<=', '>='), ('+', '-'), ('*', '/', '%')]
_COMPONENTS = {**dict(zip("xyzw", range(4))), **dict(zip("rgba", range(4))), **dict(zip("stpq", range(4)))}
_TYPES = r'(?:float|int|uint|bool|[biu]?vec[234])'
_SIZES = {"float": 1, "int": 1, "uint": 1, "bool": 1}
# `const vec2 name[4] = vec2[](a, b, c, d);`
_ARRAY = re.compile(r'(?:const )?' + _TYPES + r' (\w+)\[\d+\] = ' + _TYPES + r'\[\]\((.*)\);')


def _type_size(name):
    return _SIZES.get(name) or int(name[-1])


def parse_expression(text):
    tokens = []
    position = 0
    while position < len(text):
        match = _GLSL_TOKEN.match(text, position)
        if not match:
            if text[position:].strip():
                raise Unsupported(f"shader expression: {text[position:position + 30]}")
            break
        position = match.end()
        if match.group(1) is not None:
            tokens.append(('num', float(match.group(1))))
        elif match.group(2) is not None:
            tokens.append(('num', int(match.group(2))))
        elif match.group(3) is not None:
            tokens.append(('name', match.group(3)))
        else:
            tokens.append(('op', match.group(4)))
    index = 0

    def peek():
        return tokens[index] if index < len(tokens) else ('end', None)

    def take(operator=None):
        nonlocal index
        token = peek()
        if operator is not None and token != ('op', operator):
            raise Unsupported(f"shader expression: expected {operator} in {text[:60]}")
        index += 1
        return token

    def primary():
        kind, value = take()
        if kind == 'num':
            node = ('num', value)
        elif kind == 'name':
            if value in ('true', 'false'):
                node = ('num', value == 'true')
            elif peek() == ('op', '('):
                take()
                arguments = []
                while peek() != ('op', ')'):
                    arguments.append(ternary())
                    if peek() == ('op', ','):
                        take()
                take(')')
                node = ('call', value, arguments)
            else:
                node = ('name', value)
        elif (kind, value) == ('op', '('):
            node = ternary()
            take(')')
        else:
            raise Unsupported(f"shader expression: {text[:60]}")
        while True:
            if peek() == ('op', '.'):
                take()
                node = ('member', node, take()[1])
            elif peek() == ('op', '['):
                take()
                node = ('index', node, ternary())
                take(']')
            else:
                return node

    def unary():
        if peek() in (('op', '-'), ('op', '!'), ('op', '+')):
            operator = take()[1]
            return ('unary', operator, unary())
        return primary()

    def binary(level):
        if level == len(_BINARY):
            return unary()
        node = binary(level + 1)
        while peek()[0] == 'op' and peek()[1] in _BINARY[level]:
            operator = take()[1]
            node = ('binary', operator, node, binary(level + 1))
        return node

    def ternary():
        node = binary(0)
        if peek() == ('op', '?'):
            take()
            first = ternary()
            take(':')
            node = ('ternary', node, first, ternary())
        return node

    tree = ternary()
    if index != len(tokens):
        raise Unsupported(f"shader expression: {text[:60]}")
    return tree


class Texture:
    def __init__(self, pixels, address=("wrap", "wrap")):
        self.pixels = np.ascontiguousarray(pixels, dtype=np.float32)
        self.address = address


def _address(index, size, mode):
    if mode == "wrap":
        return np.mod(index, size)
    if mode == "mirror":
        period = np.mod(index, 2 * size)
        return np.where(period >= size, 2 * size - 1 - period, period)
    return np.clip(index, 0, size - 1)


def sample(texture, coordinates):
    """Bilinear sample of the top mip. Row 0 of the pixels is v = 0."""
    coordinates = np.atleast_2d(np.asarray(coordinates, dtype=np.float64))
    height, width = texture.pixels.shape[:2]
    if len(texture.address) > 2 and texture.address[2] == "point":
        column = _address(np.floor(coordinates[:, 0] * width).astype(np.int64), width, texture.address[0])
        row = _address(np.floor(coordinates[:, 1] * height).astype(np.int64), height, texture.address[1])
        return texture.pixels.reshape(-1, texture.pixels.shape[2])[row * width + column]
    x = coordinates[:, 0] * width - 0.5
    y = coordinates[:, 1] * height - 0.5
    x0, y0 = np.floor(x), np.floor(y)
    fx = (x - x0).astype(np.float32)[:, None]
    fy = (y - y0).astype(np.float32)[:, None]
    x0, y0 = x0.astype(np.int64), y0.astype(np.int64)
    columns = [_address(x0 + step, width, texture.address[0]) for step in (0, 1)]
    rows = [_address(y0 + step, height, texture.address[1]) for step in (0, 1)]
    flat = texture.pixels.reshape(-1, texture.pixels.shape[2])
    top = flat[rows[0] * width + columns[0]] * (1 - fx) + flat[rows[0] * width + columns[1]] * fx
    bottom = flat[rows[1] * width + columns[0]] * (1 - fx) + flat[rows[1] * width + columns[1]] * fx
    return top * (1 - fy) + bottom * fy


def _vector(size):
    def construct(*arguments):
        parts = [np.asarray(argument, dtype=np.float32) for argument in arguments]
        parts = [part.reshape(1) if part.ndim == 0 else part for part in parts]
        if len(parts) == 1 and parts[0].shape[-1] == 1:
            return np.repeat(parts[0], size, axis=-1)
        lead = max((part.shape[:-1] for part in parts), key=len)
        joined = np.concatenate([np.broadcast_to(part, lead + part.shape[-1:]) for part in parts], axis=-1)
        return joined[..., :size]
    return construct


def _dot(first, second):
    return np.sum(np.asarray(first) * np.asarray(second), axis=-1, keepdims=True)


def _mix(first, second, amount):
    if np.asarray(amount).dtype == np.bool_:
        return np.where(amount, second, first)
    return first * (1.0 - amount) + second * amount


def _smoothstep(low, high, value):
    amount = np.clip((value - low) / (high - low), 0.0, 1.0)
    return amount * amount * (3.0 - 2.0 * amount)


def _number(value):
    return np.asarray(value).astype(np.float32) if isinstance(value, np.ndarray) else float(value)


def _texture(source, coordinates, *_):
    image, sampler = source
    return sample(Texture(image.pixels, sampler), coordinates)


_FUNCTIONS = {
    "vec2": _vector(2), "vec3": _vector(3), "vec4": _vector(4),
    "float": _number, "int": lambda value: np.trunc(value) if isinstance(value, np.ndarray) else int(value),
    "mix": _mix, "smoothstep": _smoothstep, "dot": _dot,
    "clamp": lambda value, low, high: np.minimum(np.maximum(value, low), high),
    "saturate": lambda value: np.clip(value, 0.0, 1.0),
    "min": np.minimum, "max": np.maximum, "abs": np.abs, "floor": np.floor, "ceil": np.ceil,
    "fract": lambda value: value - np.floor(value), "mod": lambda value, divisor: value - divisor * np.floor(value / divisor),
    "pow": lambda base, exponent: np.power(np.maximum(base, 0.0), exponent),
    "sqrt": lambda value: np.sqrt(np.maximum(value, 0.0)),
    "inversesqrt": lambda value: 1.0 / np.sqrt(np.maximum(value, 1e-30)),
    "exp": np.exp, "exp2": np.exp2, "log": np.log, "log2": np.log2, "sin": np.sin, "cos": np.cos, "tan": np.tan,
    "sign": np.sign, "trunc": np.trunc, "round": np.round, "radians": np.radians, "degrees": np.degrees,
    "atan": lambda first, second=None: np.arctan(first) if second is None else np.arctan2(first, second),
    "step": lambda edge, value: (np.asarray(value) >= edge).astype(np.float32),
    "length": lambda value: np.sqrt(_dot(value, value)),
    "distance": lambda first, second: np.sqrt(_dot(first - second, first - second)),
    "normalize": lambda value: value / np.sqrt(_dot(value, value)),
    "cross": lambda first, second: np.cross(first, second),
    "sampler2D": lambda image, sampler: (image, sampler),
    "texture": _texture, "textureLod": _texture,
}
_OPERATORS = {'+': np.add, '-': np.subtract, '*': np.multiply, '/': np.divide, '%': np.fmod,
              '==': np.equal, '!=': np.not_equal, '<': np.less, '>': np.greater,
              '<=': np.less_equal, '>=': np.greater_equal}
_FORMULA_FUNCTIONS = {
    "SrgbGammaToLinear": srgb_to_linear,
    "SrgbLinearToGamma": lambda value: np.where(np.asarray(value) <= 0.0031308, np.asarray(value) * 12.92,
                                                1.055 * np.power(np.maximum(value, 0.0), 1.0 / 2.4) - 0.055),
}
# A loop in a paint shader walks a short fixed list. One that runs longer than this is not understood.
LOOP_LIMIT = 256


class Program:
    """One decompiled shader stage."""

    def __init__(self, source):
        self.inputs, self.outputs, self.members, self.zeros, self.constants = {}, {}, {}, {}, {}
        self.block = None
        lines = []
        for line in source.splitlines():
            stripped = re.sub(r'^SPIRV_CROSS_\w+\s*', '', line.strip())    # branch and loop hints
            stripped = re.sub(r'\s*//.*$', '', stripped)
            if stripped and not stripped.startswith(('//', '#')):
                lines.append(stripped)
        index = 0
        self.body = None
        while index < len(lines):
            line = lines[index]
            index += 1
            if line.startswith('struct '):
                members = {}
                while lines[index] != '};':
                    declared = re.fullmatch(r'(\w+) (\w+);', lines[index])
                    if declared:
                        members[declared.group(2)] = declared.group(1)
                    index += 1
                index += 1
                self.members.update(members)
            elif re.fullmatch(r'(?:layout\([^)]*\) )?uniform (?:texture2D|sampler) \w+;', line):
                continue
            elif re.fullmatch(r'(?:layout\([^)]*\) )?uniform \w+ (\w+);', line):
                self.block = line.rstrip(';').split()[-1]
            elif re.fullmatch(r'layout\(location = \d+\) (?:flat )?(?:in|out) \w+ \w+;', line):
                location = int(re.search(r'location = (\d+)', line).group(1))
                direction, kind, name = line.rstrip(';').split()[-3:]
                (self.inputs if direction == 'in' else self.outputs)[name] = (location, kind)
            elif re.fullmatch(_TYPES + r' \w+;', line):
                kind, name = line.rstrip(';').split()
                self.zeros[name] = _type_size(kind)
            elif _ARRAY.fullmatch(line):
                name, values = _ARRAY.fullmatch(line).groups()
                self.constants[name] = parse_expression(f"__array({values})")
            elif line == 'void main()':
                self.body, index = self._block(lines, index + 1)
            else:
                raise Unsupported(f"shader declaration: {line[:60]}")
        if self.body is None:
            raise Unsupported("the shader has no main function")

    def _block(self, lines, index, loop=False):
        """Statements up to the closing brace. `loop` says a `break` here leaves a loop, not a switch case."""
        statements = []
        while index < len(lines):
            line = lines[index]
            index += 1
            if line == '}' or (loop and line == '} while(false);'):
                return statements, index
            if line == 'break;':
                # A switch case ends with one and is its own block, so there it says nothing.
                if loop:
                    statements.append(('break',))
                continue
            if line == 'continue;' and loop:
                statements.append(('continue',))
                continue
            if line in ('for (;;)', 'do'):
                if lines[index] != '{':
                    raise Unsupported("a loop without a block")
                body, index = self._block(lines, index + 1, True)
                # `do { ... } while(false)` is how the decompiler writes a block that can be left early.
                statements.append(('loop' if line == 'for (;;)' else 'once', body))
                continue
            choice = re.fullmatch(r'switch \((.*)\)', line)
            if choice:
                if lines[index] != '{':
                    raise Unsupported("a switch without a block")
                index += 1
                cases, labels = [], []
                while lines[index] != '}':
                    label = re.fullmatch(r'(?:case (-?\d+)|default):', lines[index])
                    if label:
                        labels.append(None if label.group(1) is None else int(label.group(1)))
                        index += 1
                    elif lines[index] == '{' and labels:
                        if loop:
                            raise Unsupported("a switch inside a loop")
                        statements_, index = self._block(lines, index + 1)
                        cases.append((labels, statements_))
                        labels = []
                    else:
                        raise Unsupported(f"shader switch: {lines[index][:60]}")
                index += 1
                statements.append(('switch', parse_expression(choice.group(1)), cases))
                continue
            branch = re.fullmatch(r'if \((.*)\)', line)
            if branch:
                if lines[index] != '{':
                    raise Unsupported("an if without a block")
                first, index = self._block(lines, index + 1, loop)
                second = []
                if index < len(lines) and lines[index] == 'else':
                    if lines[index + 1] != '{':
                        raise Unsupported("an else without a block")
                    second, index = self._block(lines, index + 2, loop)
                statements.append(('if', parse_expression(branch.group(1)), first, second))
                continue
            listed = _ARRAY.fullmatch(line)
            if listed:
                statements.append(('declare', listed.group(1), 0, parse_expression(f"__array({listed.group(2)})")))
                continue
            element = re.fullmatch(r'(\w+)\[(.+)\] ([-+*/]?)= (.*);', line)
            if element:
                statements.append(('element', element.group(1), parse_expression(element.group(2)), element.group(3),
                                   parse_expression(element.group(4))))
                continue
            compound = re.fullmatch(r'(\w+)(?:\.([xyzwrgba]+))? ([-+*/])= (.*);', line)
            if compound:
                current = ('name', compound.group(1))
                if compound.group(2):
                    current = ('member', current, compound.group(2))
                statements.append(('assign', compound.group(1), compound.group(2),
                                   ('binary', compound.group(3), current, parse_expression(compound.group(4)))))
                continue
            declared = re.fullmatch(r'(?:const )?(' + _TYPES + r') (\w+)(?: = (.*))?;', line)
            if declared:
                expression = parse_expression(declared.group(3)) if declared.group(3) is not None else None
                statements.append(('declare', declared.group(2), _type_size(declared.group(1)), expression))
                continue
            assigned = re.fullmatch(r'(\w+)(?:\.([xyzwrgba]+))? = (.*);', line)
            if assigned:
                statements.append(('assign', assigned.group(1), assigned.group(2), parse_expression(assigned.group(3))))
                continue
            raise Unsupported(f"shader statement: {line[:60]}")
        raise Unsupported("the shader's main function does not end")

    def run(self, scope, count, uniforms, width=None):
        """Run the stage for `count` texels. `width` is the row length, for the screen-space derivatives."""
        scope = dict(scope)
        sizes = {}
        for name, size in self.zeros.items():
            scope.setdefault(name, 0.0 if size == 1 else np.zeros(size, dtype=np.float32))

        def per_texel(value):
            return isinstance(value, np.ndarray) and value.ndim == 2 and value.shape[0] == count

        def whole(value):
            """A loop counter or list position: one integer for the whole texture."""
            if per_texel(value):
                raise Unsupported("a list position that changes across the texture")
            return int(np.asarray(value).reshape(-1)[0])

        def derivative(value, axis):
            """dFdx and dFdy: the change to the next texel, as the rasterizer measures it across a quad."""
            if not per_texel(value):
                return 0.0
            if not width or count % width:
                raise Unsupported("a screen-space derivative outside a texel grid")
            grid = value.reshape(count // width, width, -1)
            if grid.shape[axis] < 2:
                return np.zeros_like(value)
            change = np.diff(grid, axis=axis)
            last = change[-1:] if axis == 0 else change[:, -1:]
            return np.concatenate([change, last], axis=axis).reshape(value.shape)

        def merge(chosen, yes, no):
            if yes is no or no is None:
                return yes
            if yes is None:
                return no
            if isinstance(yes, list) and isinstance(no, list) and len(yes) == len(no):
                return [merge(chosen, first, second) for first, second in zip(yes, no)]
            return np.where(chosen, yes, no)

        def evaluate(node):
            kind = node[0]
            if kind == 'num':
                return node[1]
            if kind == 'name':
                if node[1] == self.block:
                    return uniforms
                if node[1] not in scope or scope[node[1]] is None:
                    raise Unsupported(f"shader value {node[1]}")
                return scope[node[1]]
            if kind == 'member':
                owner = evaluate(node[1])
                if owner is uniforms:
                    value = uniforms.get(node[2])
                    size = _type_size(self.members.get(node[2], "float"))
                    if size == 1:
                        return value.reshape(-1)[0].item() if isinstance(value, np.ndarray) else value
                    value = np.asarray(value, dtype=np.float32).reshape(-1)
                    return value[:size] if len(value) >= size else np.full(size, value[0], dtype=np.float32)
                picked = [_COMPONENTS[component] for component in node[2]]
                return np.asarray(owner)[..., picked]
            if kind == 'index':
                owner = evaluate(node[1])
                if isinstance(owner, list):
                    return owner[whole(evaluate(node[2]))]
                return np.asarray(owner)[..., [whole(evaluate(node[2]))]]
            if kind == 'call':
                if node[1] == '__array':
                    return [evaluate(argument) for argument in node[2]]
                if node[1] in ('dFdx', 'dFdy'):
                    return derivative(evaluate(node[2][0]), 1 if node[1] == 'dFdx' else 0)
                function = _FUNCTIONS.get(node[1])
                if function is None:
                    raise Unsupported(f"shader function {node[1]}")
                return function(*(evaluate(argument) for argument in node[2]))
            if kind == 'unary':
                value = evaluate(node[2])
                return np.logical_not(value) if node[1] == '!' else (-value if node[1] == '-' else value)
            if kind == 'ternary':
                condition = evaluate(node[1])
                if per_texel(condition):
                    return np.where(condition, evaluate(node[2]), evaluate(node[3]))
                return evaluate(node[2]) if np.all(condition) else evaluate(node[3])
            operator, first, second = node[1], evaluate(node[2]), evaluate(node[3])
            if operator == '&&':
                return np.logical_and(first, second)
            if operator == '||':
                return np.logical_or(first, second)
            if operator == '/' and isinstance(first, int) and isinstance(second, int):
                return int(first / second)
            return _OPERATORS[operator](first, second)

        def execute(statements, scope_):
            """Run statements. Returns 'break' or 'continue' when one of them leaves the enclosing loop."""
            nonlocal scope
            outer, scope = scope, scope_
            try:
                for statement in statements:
                    if statement[0] in ('break', 'continue'):
                        return statement[0]
                    if statement[0] == 'declare':
                        sizes[statement[1]] = statement[2]
                        scope[statement[1]] = evaluate(statement[3]) if statement[3] is not None else None
                    elif statement[0] == 'once':
                        execute(statement[1], scope)
                    elif statement[0] == 'loop':
                        for _ in range(LOOP_LIMIT):
                            if execute(statement[1], scope) == 'break':
                                break
                        else:
                            raise Unsupported("a shader loop that does not end")
                    elif statement[0] == 'element':
                        _, name, position, operator, expression = statement
                        items = scope.get(name)
                        if not isinstance(items, list):
                            raise Unsupported(f"shader list {name}")
                        position, value = whole(evaluate(position)), evaluate(expression)
                        items = list(items)    # A branch works on its own copy until the branches are merged.
                        items[position] = _OPERATORS[operator](items[position], value) if operator else value
                        scope[name] = items
                    elif statement[0] == 'assign':
                        _, name, components, expression = statement
                        value = evaluate(expression)
                        if components is None:
                            scope[name] = value
                            continue
                        size = sizes.get(name) or (self.outputs.get(name) and _type_size(self.outputs[name][1])) or 4
                        current = scope.get(name)
                        if current is None:
                            current = np.zeros(size, dtype=np.float32)
                        updated = np.array(np.broadcast_to(np.asarray(current, dtype=np.float32), (count, size)))
                        picked = [_COMPONENTS[component] for component in components]
                        updated[:, picked] = np.broadcast_to(np.asarray(value, dtype=np.float32).reshape(-1, len(picked))
                                                             if np.ndim(value) else value, (count, len(picked)))
                        scope[name] = updated
                    elif statement[0] == 'switch':
                        chosen = evaluate(statement[1])
                        if per_texel(chosen):
                            raise Unsupported("a switch on a value that changes across the texture")
                        chosen = int(np.asarray(chosen).reshape(-1)[0])
                        block = next((block for labels, block in statement[2] if chosen in labels), None)
                        if block is None:
                            block = next((block for labels, block in statement[2] if None in labels), [])
                        execute(block, scope)
                    else:
                        _, condition, first, second = statement
                        chosen = evaluate(condition)
                        if not per_texel(chosen):
                            left = execute(first if np.all(chosen) else second, scope)
                            if left:
                                return left
                            continue
                        when_true, when_false = dict(scope), dict(scope)
                        left = execute(first, when_true)
                        if left != execute(second, when_false):
                            raise Unsupported("a shader loop that ends at different times across the texture")
                        for name in dict.fromkeys((*when_true, *when_false)):
                            scope[name] = merge(chosen, when_true.get(name), when_false.get(name))
                        if left:
                            return left
                return None
            finally:
                scope = outer

        with np.errstate(all='ignore'):
            for name, node in self.constants.items():
                scope[name] = evaluate(node)
            execute(self.body, scope)
        return scope


def split_programs(text):
    """Split the converter's output for a material into its vertex and pixel shader sources."""
    parts = re.split(r'^// (VertexShader|PixelShader) program\s*$', text, flags=re.M)
    programs = dict(zip(parts[1::2], parts[2::2]))
    if "VertexShader" not in programs or "PixelShader" not in programs:
        raise Unsupported("the paint shader variant could not be decompiled")
    return programs["VertexShader"], programs["PixelShader"]


def static_combos(values):
    """The shader's static combos mirror the material's features: F_PAINT_STYLE selects S_PAINT_STYLE."""
    return {"S_" + name[2:]: int(value) for name, value in values.items()
            if name.startswith("F_") and isinstance(value, (int, float))}


def sampler_address(name, uniforms):
    modes = {0: "wrap", 1: "mirror", 2: "clamp"}
    if "Clamp" in name:
        return ("clamp", "clamp")
    if "Wrap" in name:
        return ("wrap", "wrap")
    if "Mirror" in name:
        return ("mirror", "mirror")
    if name in ("g_sAniso", "g_sPoint"):
        # The decompiled shader does not print these two samplers' states. Source 2's stock ones repeat.
        return ("wrap", "wrap", "point") if name == "g_sPoint" else ("wrap", "wrap")
    if name == "AddressU_dynamic_AddressV_dynamic":
        # The pattern is the only texture with a sampling mode of its own.
        chosen = (int(uniforms.number("g_nPatternTextureHorizontalSampling")),
                  int(uniforms.number("g_nPatternTextureVerticalSampling")))
        if chosen[0] in modes and chosen[1] in modes:
            return (modes[chosen[0]], modes[chosen[1]])
    raise Unsupported(f"texture sampler {name}")


def passthrough_outputs(vertex_source):
    """For a vertex stage the converter could only print as HLSL: {output location: texture coordinate columns}.

    Returns None for a GLSL stage. The HLSL form is accepted only when every output is a plain copy of the
    texture coordinates, which is all a paint shader's full-texture pass needs.
    """
    if "HLSL reflection" not in vertex_source:
        return None
    body = re.search(r'void MainVs_inner\(\)\s*\{(.*?)\n\}', vertex_source, re.S)
    if not body:
        raise Unsupported("the paint shader's vertex stage could not be read")
    outputs = {}
    for target, value in re.findall(r'^\s*(output_\d+)(?:\.\w+)? = (.*);', body.group(1), re.M):
        copied = re.fullmatch(r'float4\(vTextureCoords\.([xy]{4})\)', value)
        location = re.search(r'float4 ' + target + r' : TEXCOORD(\d+);', vertex_source)
        if not copied or not location:
            raise Unsupported("the paint shader's vertex stage does more than pass the texture coordinates on")
        outputs[int(location.group(1))] = ["xy".index(axis) for axis in copied.group(1)]
    if not outputs:
        raise Unsupported("the paint shader's vertex stage could not be read")
    return outputs


def evaluate_shader(vertex_source, pixel_source, values, parameters, load_pixels, size=DEFAULT_SIZE, rows=STRIP_ROWS):
    """Run a paint shader variant for every texel. Returns the stored texture as (size, size, 4) bytes."""
    combos = static_combos(values)
    uniforms = Uniforms(values, parameters, combos)
    passed = passthrough_outputs(vertex_source)
    vertex, pixel = None if passed else Program(vertex_source), Program(pixel_source)
    bindings = {}
    for kind, name in re.findall(r'uniform (texture2D|sampler) (\w+);', pixel_source):
        if kind == 'sampler':
            bindings[name] = sampler_address(name, uniforms)
            continue
        resource = values.get(name)
        if not isinstance(resource, str) or not resource:
            raise Unsupported(f"the paint has no texture for {name}")
        pixels = load_pixels(resource)
        if parameters.reads_srgb(name, combos):
            pixels = np.concatenate([srgb_to_linear(pixels[..., :3]), pixels[..., 3:]], axis=-1)
        bindings[name] = Texture(pixels)

    result = np.empty((size, size, 4), dtype=np.uint8)
    across = (np.arange(size, dtype=np.float32) + 0.5) / size
    for start in range(0, size, rows):
        stop = min(size, start + rows)
        down = (np.arange(start, stop, dtype=np.float32) + 0.5) / size
        coordinates = np.stack(np.meshgrid(across, down), axis=-1).reshape(-1, 2)
        count = len(coordinates)
        if passed:
            by_location = {location: coordinates[:, picked] for location, picked in passed.items()}
        else:
            given = {name: coordinates if name == "vTexCoord" else np.zeros(_type_size(kind), dtype=np.float32)
                     for name, (_, kind) in vertex.inputs.items()}
            produced = vertex.run(given, count, uniforms)
            by_location = {location: produced.get(name) for name, (location, _) in vertex.outputs.items()}
        scope = dict(bindings)
        for name, (location, _) in pixel.inputs.items():
            scope[name] = by_location.get(location)
        shaded = pixel.run(scope, count, uniforms, size)
        output = next(name for name, (location, _) in pixel.outputs.items() if location == 0)
        color = np.broadcast_to(np.asarray(shaded[output], dtype=np.float32), (count, 4))
        # The target is an sRGB texture: the color is encoded on write, alpha is stored as is.
        stored = np.concatenate([linear_to_srgb(color[:, :3]), np.clip(np.nan_to_num(color[:, 3:]), 0.0, 1.0)], axis=-1)
        result[start:stop] = np.rint(stored * 255.0).astype(np.uint8).reshape(stop - start, size, 4)
    return result


def write_png(path, pixels):
    height, width = pixels.shape[:2]
    rows = np.concatenate([np.zeros((height, 1), dtype=np.uint8), pixels.reshape(height, width * 4)], axis=1)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                           + chunk(b"IDAT", zlib.compress(rows.tobytes(), 6)) + chunk(b"IEND", b""))


# ---------------------------------------------------------------------------------------------
# The installed game
# ---------------------------------------------------------------------------------------------

class GameAssets:
    """Reads recipes, materials, textures and shaders from the installed game through the converter."""

    def __init__(self, converter, package, cache, read_image):
        self.converter, self.package = Path(converter), Path(package)
        self.shaders = self.package.with_name("shaders_vulkan_dir.vpk")
        self.cache = Path(cache) / "skins"
        self.read_image = read_image
        self.materials, self.documents, self.textures, self.parameter_sets = {}, {}, {}, {}
        self._items = None
        stamp = [(str(file), file.stat().st_size, file.stat().st_mtime_ns)
                 for file in (self.converter, self.package, self.shaders) if file.is_file()]
        self.stamp = hashlib.sha256(json.dumps(stamp).encode()).hexdigest()[:16]

    def _run(self, package, *arguments):
        return subprocess.run([str(self.converter), "-i", str(package), *arguments], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", check=False)

    def key(self, *parts):
        return hashlib.sha256(json.dumps([self.stamp, *parts]).encode()).hexdigest()[:20]

    def document(self, resource):
        resource = resource.replace('\\', '/')
        if resource not in self.documents:
            result = self._run(self.package, "-f", resource + "_c", "--block", "DATA")
            marker = '--- Data for block "DATA" ---'
            if result.returncode or marker not in result.stdout:
                raise Unsupported(f"{resource} is not in the installed game")
            self.documents[resource] = parse_kv3(result.stdout.split(marker, 1)[1])
        return self.documents[resource]

    def material(self, resource):
        resource = resource.replace('\\', '/')
        if resource not in self.materials:
            self.materials[resource] = Material(self.document(resource))
        return self.materials[resource]

    def _extract(self, package, resource, folder, patterns, raw=False):
        def extracted(root):
            return [file for pattern in patterns for file in root.rglob(pattern)] if root.is_dir() else []

        if not extracted(folder):
            folder.parent.mkdir(parents=True, exist_ok=True)
            with TemporaryDirectory(dir=folder.parent, prefix="extract-") as directory:
                staged = Path(directory) / "files"
                options = ("--texture_decode_flags", "none") if raw else ()
                self._run(package, "-f", resource, "-d", "-o", str(staged), "--quiet", *options)
                if not extracted(staged):
                    raise Unsupported(f"{resource} could not be read from the installed game")
                try:
                    staged.rename(folder)
                except OSError:
                    # Another export wrote the same folder first. Fill in whatever it lacks.
                    for source in staged.rglob('*'):
                        target = folder / source.relative_to(staged)
                        if source.is_file() and not target.is_file():
                            target.parent.mkdir(parents=True, exist_ok=True)
                            source.replace(target)
        found = extracted(folder)
        if not found:
            raise Unsupported(f"{resource} could not be read from the installed game")
        return found[0]

    def sticker_markup(self, model):
        """A weapon model's own list of sticker positions, empty for a model that has none."""
        info = self.document(model.removesuffix('_c')).get("m_modelInfo") or {}
        text = info.get("m_keyValueText") or ""
        return (parse_kv3(text).get("StickerMarkup") or []) if text.strip() else []

    def material_text(self, resource):
        """The material as Source 2 Viewer writes it, which spells out its dynamic expressions."""
        resource = resource.replace('\\', '/')
        folder = self.cache / "materials" / self.key(resource)
        return self._extract(self.package, resource + "_c", folder, ("*.vmat",)).read_text(encoding="utf-8",
                                                                                          errors="replace")

    def items_game(self):
        if self._items is None:
            resource = "scripts/items/items_game.txt"
            file = self._extract(self.package, resource, self.cache / "items" / self.key(resource), ("items_game.txt",))
            self._items = file.read_text(encoding="utf-8", errors="replace")
        return self._items

    def image_file(self, resource, raw=False):
        """The texture as an image file. `raw` keeps the stored channels, without undoing their packing."""
        resource = resource.replace('\\', '/')
        folder = self.cache / "textures" / (self.key("raw", resource) if raw else self.key(resource))
        return self._extract(self.package, resource + "_c", folder, ("*.png", "*.exr", "*.tga", "*.jpg"), raw=raw)

    def pixels(self, resource):
        resource = resource.replace('\\', '/')
        if resource not in self.textures:
            self.textures[resource] = np.asarray(self.read_image(self.image_file(resource)), dtype=np.float32)
        return self.textures[resource]

    def glove_pixels(self, resource):
        # The glove shader decodes HemiOct from RG itself. Converting it
        # to a tangent RGB normal during extraction would decode it twice.
        if "normal" not in Path(resource).stem.lower():
            return self.pixels(resource)
        key = ("raw", resource)
        if key not in self.textures:
            folder = self.cache / "textures" / self.key(*key)
            file = self._extract(self.package, resource + "_c", folder, ("*.png",), raw=True)
            self.textures[key] = np.asarray(self.read_image(file), dtype=np.float32)
        return self.textures[key]

    def parameters(self, shader):
        if shader not in self.parameter_sets:
            resource = f"shaders/vfx/{Path(shader).stem}_vulkan_50_features.vcs"
            file = self._extract(self.shaders, resource, self.cache / "shaders" / self.key(resource), ("*.vfx",))
            self.parameter_sets[shader] = ShaderParameters(file.read_text(encoding="utf-8", errors="replace"))
        return self.parameter_sets[shader]

    def programs(self, material, combos):
        selected = ','.join(f"{name}={value}" for name, value in sorted(combos.items()))
        file = self.cache / "shaders" / (self.key(material, selected) + ".glsl")
        if not file.is_file():
            result = self._run(self.package, "-f", material + "_c", "--shader_combo", selected, "--quiet")
            if result.returncode or "PixelShader program" not in result.stdout or "void main()" not in result.stdout:
                raise Unsupported(f"the paint shader variant for {material} could not be decompiled")
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(result.stdout, encoding="utf-8")
        return split_programs(file.read_text(encoding="utf-8"))


def recipe_resource(kit, glove=False):
    """The recipe a paint kit names, or the folder older kits were converted into."""
    path = kit.get("composite_material_path")
    if path:
        return path
    return ("gloves/paints/" if glove else "weapons/paints/legacy/") + kit["name"] + ".vcompmat"


# The textures each paint shader's recipe is rebuilt from, and the name each is saved under. The weapon
# shader packs roughness (red) and metalness (green) into g_tMetalness. The glove shader writes metalness
# to the green of g_tMetalness and roughness to the blue of g_tNormal.
PAINT_TEXTURES = {
    "csgo_customweapon.vfx": {"g_tColor": "color", "g_tMetalness": "surface"},
    "csgo_customglove.vfx": {"g_tColor": "color", "g_tMetalness": "surface", "g_tNormal": "normal"},
}


def bake_finish(assets, material_name, finish, size=DEFAULT_SIZE, glove=False):
    """Paint one material of a skinned model. Returns {texture parameter: file, ..., "kit": name} or None."""
    kit = find_paint_kit(assets.items_game(), finish["paintKit"])
    if not kit or "name" not in kit:
        raise Unsupported(f"paint kit {finish['paintKit']} is not in the installed game")
    target = assets.material(material_name)
    key = assets.key(material_name, kit["name"], int(finish.get("seed", 0)), round(float(finish.get("wear", 0.0)), 5), size)
    if glove:
        key = assets.key("glove-hemi-oct-v2", key)
    recipe = load_recipe(recipe_resource(kit, glove), assets.document)
    outcome = run_recipe(recipe, target, assets.material, int(finish.get("seed", 0)), float(finish.get("wear", 0.0)))
    if outcome is None:
        return None
    jobs = outcome["jobs"]
    if any(not job["material"] for job in jobs.values()):
        raise Unsupported("the recipe paints without a paint material")
    shaders = {assets.material(job["material"]).shader for job in jobs.values()}
    if len(shaders) != 1 or not shaders <= set(PAINT_TEXTURES):
        raise Unsupported(f"the paint shader {', '.join(sorted(shaders)) or 'is missing'}")
    wanted = PAINT_TEXTURES[shaders.pop()]
    # A glove recipe also generates occlusion and gloss textures, which are not rebuilt.
    if not set(wanted) <= set(jobs):
        raise Unsupported(f"the recipe generates {sorted(jobs)}")
    files = {name: assets.cache / "baked" / f"{key}-{label}.png" for name, label in wanted.items()}
    if not all(file.is_file() for file in files.values()):
        baked = {}
        for name in files:
            job = jobs[name]
            shader = assets.material(job["material"]).shader
            vertex, pixel = assets.programs(job["material"], static_combos(job["values"]))
            read = assets.glove_pixels if glove and isinstance(assets, GameAssets) else assets.pixels
            baked[name] = evaluate_shader(vertex, pixel, job["values"], assets.parameters(shader), read, size)
        files["g_tColor"].parent.mkdir(parents=True, exist_ok=True)
        for name, pixels in baked.items():
            staged = files[name].with_suffix(".tmp")
            write_png(staged, pixels)
            staged.replace(files[name])
    return {**files, "kit": kit["name"], "unrolled": bool(outcome["unrolled"])}


# ---------------------------------------------------------------------------------------------
# Blender
# ---------------------------------------------------------------------------------------------

def read_image_pixels(file):
    """Load an extracted texture as stored values, first row at the top."""
    import bpy
    image = bpy.data.images.load(str(file), check_existing=False)
    try:
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'CHANNEL_PACKED'
        width, height = image.size
        if not width or not height:
            raise Unsupported(f"{Path(file).name} could not be read")
        values = np.empty(width * height * 4, dtype=np.float32)
        image.pixels.foreach_get(values)
    finally:
        bpy.data.images.remove(image)
    return values.reshape(height, width, 4)[::-1].copy()


def _upstream_image(socket):
    """The image texture that feeds a socket, looking through mixes and tints."""
    pending, seen = [socket], set()
    while pending:
        current = pending.pop(0)
        for link in current.links:
            node = link.from_node
            if node in seen:
                continue
            seen.add(node)
            if node.type == 'TEX_IMAGE':
                return node
            pending.extend(node.inputs)
    return None


def connect_glove_normal(tree, shader, packed):
    """Decode the painted RG tangent normal and retain B as roughness."""
    from blender_take_layers import Graph
    g = Graph(tree)
    start = set(tree.nodes)
    r, green, rough = packed.outputs[:3]
    x = g.sub(g.add(r, green), 256 / 255)
    y = g.sub(green, r)
    z = g.sub(1, g.add(g.abs(x), g.abs(y)))
    vector = g.normalize(g.combine(x, y, z))
    encoded = g.vadd(g.vscale(vector, .5), (.5, .5, .5))
    normal = g.node('ShaderNodeNormalMap', label="Glove finish detail")
    g.set(normal.inputs['Color'], encoded)
    g.set(shader.inputs['Normal'], normal.outputs['Normal'])
    g.set(shader.inputs['Roughness'], rough)
    # Keep the decoder out of the glTF material's original node layout.
    for i, node in enumerate(n for n in tree.nodes if n not in start):
        node.location = (shader.location.x - 1140 + 200 * (i // 3), shader.location.y - 1540 - 250 * (i % 3))


def painted_material(material, baked, label):
    """Copy a weapon material and replace its color, roughness and metalness with the painted textures."""
    import bpy
    painted = material.copy()
    painted.name = f"{material.name} ({label})"
    tree = painted.node_tree
    shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None) if tree else None
    color = _upstream_image(shader.inputs['Base Color']) if shader else None
    if color is None:
        bpy.data.materials.remove(painted)
        raise Unsupported(f"{material.name} has no color texture to repaint")
    color.image = bpy.data.images.load(str(baked["g_tColor"]), check_existing=True)

    def channels_of(parameter, label_, row):
        surface = tree.nodes.new('ShaderNodeTexImage')
        surface.label = label_
        surface.location = (color.location.x, color.location.y - 320 * row)
        surface.image = bpy.data.images.load(str(baked[parameter]), check_existing=True)
        surface.image.colorspace_settings.name = 'Non-Color'
        surface.image.alpha_mode = 'CHANNEL_PACKED'
        if color.inputs['Vector'].is_linked:
            tree.links.new(color.inputs['Vector'].links[0].from_socket, surface.inputs['Vector'])
        channels = tree.nodes.new('ShaderNodeSeparateColor')
        channels.location = (surface.location.x + 300, surface.location.y)
        tree.links.new(surface.outputs['Color'], channels.inputs['Color'])
        return channels

    if "g_tNormal" in baked:    # glove layout
        tree.links.new(channels_of("g_tMetalness", "Painted metalness (green)", 1).outputs['Green'],
                       shader.inputs['Metallic'])
        normal = channels_of("g_tNormal", "Painted normal (RG), roughness (blue)", 2)
        connect_glove_normal(tree, shader, normal)
    else:
        channels = channels_of("g_tMetalness", "Painted roughness (red), metalness (green)", 1)
        tree.links.new(channels.outputs['Red'], shader.inputs['Roughness'])
        tree.links.new(channels.outputs['Green'], shader.inputs['Metallic'])
    painted["mvm_finish"] = label
    return painted


def apply_finishes(roots, assets, size=DEFAULT_SIZE, progress=None):
    """Repaint every replayed model whose recording carries a finish. Returns (painted models, skipped notes)."""
    painted_models, notes, made = 0, [], {}
    for index, root in enumerate(roots, 1):
        if progress:
            progress(f"Preparing model finish {index} of {len(roots)}")
        try:
            finish = json.loads(root.get("source_finish") or "null")
        except ValueError:
            finish = None
        if not finish or not finish.get("paintKit"):
            continue
        # A first-person attachment carries a finish only when it is the viewer's glove model.
        role = root.get("source_role") or ""
        glove = role in {"gloves", "povGloves", "viewAttachment"}
        # Keep first-person viewmodels/gloves at full bake size; distant third-person world
        # weapons/gloves bake 4x faster at 1024px without losing visible fidelity.
        bake_size = size if role in {"viewWeapon", "viewAttachment", "povWeapon", "povGloves"} else min(size, 1024)
        changed = False
        for obj in root.children_recursive:
            if obj.type != 'MESH':
                continue
            for slot in obj.material_slots:
                material = slot.material
                source = material.get("vmat") if material else None
                name = source.get("Name") if source else None
                if not name:
                    continue
                key = (material, finish["paintKit"], finish.get("seed", 0), round(float(finish.get("wear", 0.0)), 5), bake_size)
                try:
                    if key not in made:
                        if isinstance(assets, GameAssets) and sum(t.nbytes for t in assets.textures.values()) > 512 * 1024**2:
                            assets.textures.clear()
                        baked = bake_finish(assets, name, finish, bake_size, glove)
                        made[key] = baked and painted_material(
                            material, baked, f"{baked['kit']} seed {int(finish.get('seed', 0))}")
                        if baked and baked.get("unrolled"):
                            notes.append(f"{root.name}: {baked['kit']} on {material.name} is painted without its random "
                                         "placement, because the game's second seed is not recorded")
                except Exception as reason:  # One odd recipe must not end the export.
                    made[key] = None
                    notes.append(f"{root.name}: paint kit {finish['paintKit']} was not rebuilt ({why(reason)})")
                if made[key] is not None:
                    slot.link = 'OBJECT'
                    slot.material = made[key]
                    changed = True
        painted_models += changed
    return painted_models, list(dict.fromkeys(notes))
