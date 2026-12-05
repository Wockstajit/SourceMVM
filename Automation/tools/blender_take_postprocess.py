"""The map's own CS2 post processing, rebuilt in the Blender compositor.

CS2 shows a lit frame through the map's master post processing volume: auto exposure held
inside the volume's range, the tonemap curve of its .vpost file and that file's color
correction table. The steps follow ValveResourceFormat's post_processing shader. Bloom,
vignette and dither are not rebuilt.
"""
import re
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

import bpy

GROUP = "Source post processing"
MIDDLE_GREY = 0.18
PRE_TONEMAP_SCALE = 2.8
CURVE = ("ExposureBias", "ShoulderStrength", "LinearStrength", "LinearAngle", "ToeStrength", "ToeNum", "ToeDenom",
         "WhitePoint")


def entity_blocks(text):
    """The keyvalues of each entity in a decompiled .vents file."""
    for block in re.split(r'^=+\d+=+\s*$', text, flags=re.MULTILINE):
        values = {}
        for line in block.splitlines():
            parts = line.split(None, 1)
            if len(parts) == 2:
                values[parts[0].lower()] = parts[1].strip().strip('"')
        if values:
            yield values


def master_volume(text):
    """The enabled master post_processing_volume of an entity list, or None."""
    volumes = [e for e in entity_blocks(text) if e.get("classname") == "post_processing_volume"
               and e.get("startdisabled", "false") not in ("true", "1") and "postprocessing" in e]
    volume = next((e for e in volumes if e.get("master") in ("true", "1")), None)
    if volume is None:
        return None
    resource = re.search(r'"([\w./-]+\.vpost)"', volume["postprocessing"] + '"')
    resource = resource or re.search(r'([\w./-]+\.vpost)', volume["postprocessing"])
    if resource is None or '..' in Path(resource[1]).parts:
        return None
    enabled = volume.get("enableexposure") in ("true", "1")
    low = float(volume.get("minexposure", 0.25)) if enabled else 1.0
    high = float(volume.get("maxexposure", 8.0)) if enabled else 1.0
    return {"resource": resource[1], "exposure": (low, max(low, high))}


def parse_post_process(text):
    """Curve settings and color correction table from the DATA block of a .vpost file."""
    curve = {}
    for name in CURVE:
        found = re.search(rf'\bm_fl{name} = (-?[\d.]+(?:[eE][-+]?\d+)?)', text)
        if found:
            curve[name] = float(found[1])
    if "m_bHasTonemapParams = true" not in text or len(curve) != len(CURVE):
        return None
    table, size = None, 0
    dimension = re.search(r'm_nColorCorrectionVolumeDim = (\d+)', text)
    data = re.search(r'm_colorCorrectionVolumeData =\s*#\[([0-9A-Fa-f\s]*)\]', text)
    if "m_bHasColorCorrection = true" in text and dimension and data:
        size = int(dimension[1])
        table = bytes.fromhex("".join(data[1].split()))
        if size < 2 or len(table) != size ** 3 * 4:
            raise ValueError("The map's color correction table has an unexpected size.")
    return {"curve": curve, "lut": table, "size": size}


def read_post_process(map_name, package, converter, gameinfo):
    """The master volume's settings for a map package, or None when it authors none."""
    with TemporaryDirectory(prefix="mvm-post-") as directory:
        command = [str(converter), "-i", str(package), "-f", f"maps/{map_name}/entities/default_ents.vents_c",
                   "-d", "-o", directory, "--quiet"]
        subprocess.run(command, capture_output=True, check=False)
        entities = next(Path(directory).rglob("*.vents"), None)
        volume = master_volume(entities.read_text(encoding="utf-8", errors="replace")) if entities else None
    if volume is None:
        return None
    for source in (package, gameinfo.with_name("pak01_dir.vpk")):
        result = subprocess.run([str(converter), "-i", str(source), "-f", volume["resource"] + "_c", "-b", "DATA"],
                                capture_output=True, encoding="utf-8", errors="replace", check=False)
        settings = parse_post_process(result.stdout)
        if settings:
            return {**settings, **volume}
    return None


def lookup_image(name, table, size):
    """The color table as a strip of blue slices, red across each slice and green up."""
    image = bpy.data.images.new(f"{name} color correction", size * size, size, alpha=True,
                                float_buffer=True, is_data=True)
    pixels = [0.0] * (size * size * size * 4)
    for blue in range(size):
        for green in range(size):
            for red in range(size):
                source = ((blue * size + green) * size + red) * 4
                target = (green * size * size + blue * size + red) * 4
                pixels[target:target + 3] = (table[source] / 255, table[source + 1] / 255, table[source + 2] / 255)
                pixels[target + 3] = 1.0
    image.pixels.foreach_set(pixels)
    image.pack()
    return image


class Nodes:
    def __init__(self, tree):
        self.tree = tree
        self.column = 0

    def new(self, kind, **settings):
        node = self.tree.nodes.new(kind)
        for key, value in settings.items():
            setattr(node, key, value)
        node.location = (self.column * 170, -(self.column % 3) * 90)
        self.column += 1
        return node

    def put(self, socket, value):
        if isinstance(value, bpy.types.NodeSocket):
            self.tree.links.new(value, socket)
        else:
            socket.default_value = value

    def math(self, operation, a, b=None, c=None):
        node = self.new('ShaderNodeMath', operation=operation)
        for index, value in enumerate((a, b, c)):
            if value is not None:
                self.put(node.inputs[index], value)
        return node.outputs[0]

    def vector(self, operation, a, b=None):
        node = self.new('ShaderNodeVectorMath', operation=operation)
        for index, value in enumerate((a, b)):
            if value is not None:
                self.put(node.inputs[index], (value,) * 3 if isinstance(value, float) else value)
        return node.outputs['Value' if operation == 'LENGTH' else 'Vector']

    def convert(self, image, source, target):
        node = self.new('CompositorNodeConvertColorSpace')
        node.from_color_space, node.to_color_space = source, target
        self.put(node.inputs['Image'], image)
        return node.outputs['Image']


def tonemap(n, color, curve):
    """The Uncharted 2 curve, per channel."""
    a, b, c = curve["ShoulderStrength"], curve["LinearStrength"], curve["LinearAngle"]
    d, e, f = curve["ToeStrength"], curve["ToeNum"], curve["ToeDenom"]

    def value(x):
        return (x * (x * a + c * b) + d * e) / (x * (x * a + b) + d * f) - e / f

    top = n.vector('ADD', n.vector('MULTIPLY', color, n.vector('ADD', n.vector('MULTIPLY', color, float(a)), float(c * b))),
                   float(d * e))
    bottom = n.vector('ADD', n.vector('MULTIPLY', color, n.vector('ADD', n.vector('MULTIPLY', color, float(a)), float(b))),
                      float(d * f))
    mapped = n.vector('SUBTRACT', n.vector('DIVIDE', top, bottom), float(e / f))
    return n.vector('MULTIPLY', mapped, float(1 / value(2 ** curve["WhitePoint"])))


def color_correct(n, color, image, size):
    """Trilinear lookup in the strip: bilinear in two blue slices, then a mix."""
    clamped = n.vector('MINIMUM', n.vector('MAXIMUM', color, 0.0), 1.0)
    split = n.new('ShaderNodeSeparateXYZ')
    n.put(split.inputs[0], clamped)
    red, green, blue = split.outputs[:3]
    position = n.math('MULTIPLY', blue, float(size - 1))
    lower = n.math('FLOOR', position)
    upper = n.math('MINIMUM', n.math('ADD', lower, 1.0), float(size - 1))
    across = n.math('MULTIPLY_ADD', red, float(size - 1), 0.5)
    height = n.math('MULTIPLY_ADD', green, float((size - 1) / size), float(0.5 / size))
    table = n.new('CompositorNodeImage')
    table.image = image
    samples = []
    for part in (lower, upper):
        coordinates = n.new('ShaderNodeCombineXYZ')
        n.put(coordinates.inputs['X'], n.math('DIVIDE', n.math('MULTIPLY_ADD', part, float(size), across),
                                              float(size * size)))
        n.put(coordinates.inputs['Y'], height)
        n.put(coordinates.inputs['Z'], 1.0)  # Map UV weighs each sample by the third component.
        sample = n.new('CompositorNodeMapUV')
        n.put(sample.inputs['Image'], table.outputs['Image'])
        n.put(sample.inputs['UV'], coordinates.outputs[0])
        sample.inputs['Interpolation'].default_value = 'Bilinear'
        sample.inputs['Extension X'].default_value = 'Extend'
        sample.inputs['Extension Y'].default_value = 'Extend'
        samples.append(sample.outputs['Image'])
    fraction = n.math('SUBTRACT', position, lower)
    difference = n.vector('SUBTRACT', samples[1], samples[0])
    scaled = n.new('ShaderNodeVectorMath', operation='SCALE')
    n.put(scaled.inputs[0], difference)
    n.put(scaled.inputs['Scale'], fraction)
    return n.vector('ADD', samples[0], scaled.outputs['Vector'])


def post_process_group(settings, name):
    """Scene linear in, scene linear out, so that the Standard view shows CS2's display color."""
    curve = settings["curve"]
    tree = bpy.data.node_groups.new(f"{GROUP} - {name}", 'CompositorNodeTree')
    tree["mvm_post_processing"] = settings["resource"]
    tree.interface.new_socket("Image", in_out='INPUT', socket_type='NodeSocketColor')
    tree.interface.new_socket("Exposure", in_out='INPUT', socket_type='NodeSocketFloat')
    tree.interface.new_socket("Image", in_out='OUTPUT', socket_type='NodeSocketColor')
    n = Nodes(tree)
    entry = n.new('NodeGroupInput')
    straight = n.new('CompositorNodePremulKey')
    n.put(straight.inputs['Image'], entry.outputs['Image'])
    straight.inputs['Type'].default_value = 'To Straight'
    alpha = n.new('CompositorNodeSeparateColor')
    n.put(alpha.inputs['Image'], entry.outputs['Image'])
    scale = n.math('MULTIPLY', entry.outputs['Exposure'], float(2 ** curve["ExposureBias"] * PRE_TONEMAP_SCALE))
    exposed = n.new('ShaderNodeVectorMath', operation='SCALE')
    n.put(exposed.inputs[0], straight.outputs['Image'])
    n.put(exposed.inputs['Scale'], scale)
    limited = n.vector('MINIMUM', n.vector('MAXIMUM', exposed.outputs['Vector'], 0.0), float(2 ** curve["WhitePoint"]))
    color = n.convert(tonemap(n, limited, curve), 'Linear Rec.709', 'sRGB')
    if settings["lut"]:
        color = color_correct(n, color, lookup_image(name, settings["lut"], settings["size"]), settings["size"])
    linear = n.convert(color, 'sRGB', 'Linear Rec.709')
    restored = n.new('CompositorNodeSetAlpha')
    n.put(restored.inputs['Image'], linear)
    n.put(restored.inputs['Alpha'], alpha.outputs['Alpha'])
    restored.inputs['Type'].default_value = 'Replace Alpha'
    premultiplied = n.new('CompositorNodePremulKey')
    n.put(premultiplied.inputs['Image'], restored.outputs['Image'])
    premultiplied.inputs['Type'].default_value = 'To Premultiplied'
    output = n.new('NodeGroupOutput')
    n.put(output.inputs['Image'], premultiplied.outputs['Image'])
    return tree


def add_post_processing(scene, settings, name):
    """Run every render layer through the map's post processing before captured layers mix in.

    Returns the number of render layers routed through it.
    """
    tree = scene.compositing_node_group
    if tree is None:
        tree = bpy.data.node_groups.new("Replay world", 'CompositorNodeTree')
        tree.interface.new_socket(name="Image", in_out='OUTPUT', socket_type='NodeSocketColor')
        scene.compositing_node_group = tree
        world = tree.nodes.new('CompositorNodeRLayers')
        output = tree.nodes.new('NodeGroupOutput')
        output.location = (520, 0)
        tree.links.new(world.outputs['Image'], output.inputs['Image'])
    layers = [node for node in tree.nodes if node.type == 'R_LAYERS']
    main = next(node for node in layers if node.scene in (None, scene))
    group = post_process_group(settings, name)
    low, high = settings["exposure"]
    exposure = None
    if high > low:
        # Auto exposure: place the frame's mean luminance on middle grey, inside the authored range.
        levels = tree.nodes.new('CompositorNodeLevels')
        levels.location = (main.location.x, main.location.y + 460)
        tree.links.new(main.outputs['Image'], levels.inputs['Image'])
        wanted = tree.nodes.new('ShaderNodeMath')
        wanted.operation = 'DIVIDE'
        wanted.inputs[0].default_value = MIDDLE_GREY
        wanted.location = (levels.location.x + 180, levels.location.y)
        tree.links.new(levels.outputs['Mean'], wanted.inputs[1])
        exposure = tree.nodes.new('ShaderNodeClamp')
        exposure.label = "CS2 auto exposure range"
        exposure.inputs['Min'].default_value, exposure.inputs['Max'].default_value = low, high
        exposure.location = (wanted.location.x + 180, wanted.location.y)
        tree.links.new(wanted.outputs[0], exposure.inputs['Value'])
    for layer in layers:
        consumers = [link.to_socket for link in layer.outputs['Image'].links
                     if link.to_node.type != 'LEVELS']
        node = tree.nodes.new('CompositorNodeGroup')
        node.node_tree = group
        node.label = "CS2 post processing"
        node.location = (layer.location.x + 40, layer.location.y - 40)
        node.inputs['Exposure'].default_value = low
        if exposure is not None:
            tree.links.new(exposure.outputs['Result'], node.inputs['Exposure'])
        tree.links.new(layer.outputs['Image'], node.inputs['Image'])
        for socket in consumers:
            tree.links.new(node.outputs['Image'], socket)
    scene.view_settings.view_transform = 'Standard'
    scene.render.compositor_device = 'CPU'
    return len(layers)
