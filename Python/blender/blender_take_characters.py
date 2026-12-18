"""Cloth shading for replayed characters (csgo_character.vfx, F_CLOTH_SHADING).

The game does not light cloth with the glossy lobe the glTF conversion gives every surface. Where
the cloth mask is set it swaps that lobe for a sheen, which reflects almost nothing face-on and
brightens toward the silhouette, colored by the fabric. Left as plain gloss, dark fabric mirrors
the sky and reads as shiny plastic.

The mask is the blue channel of g_tMetalness with the metal parts (green) removed. The sheen
color is g_flSheenTintColor * sqrt(albedo) * g_flSheenScale.
"""

import bpy

CLOTH_SHADERS = {"csgo_character.vfx"}
# Principled's specular level that gives the game's 4% reflectance on the parts that are not cloth.
PLAIN_SPECULAR = 0.5


def restore_cloth_shading(materials, load_texture):
    """Swap gloss for sheen on the cloth of character materials. Returns how many were changed."""
    adjusted = 0
    for material in materials:
        source = material.get("vmat")
        if not source or source.get("ShaderName") not in CLOTH_SHADERS or not material.node_tree \
                or "mvm_cloth" in material or source.get("IntParams", {}).get("F_CLOTH_SHADING") != 1:
            continue
        tree = material.node_tree
        shader = next((node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED'), None)
        resource = source.get("TextureParams", {}).get("g_tMetalness")
        if shader is None or not isinstance(resource, str):
            continue
        image = load_texture(resource)
        if image is None:
            continue
        image.colorspace_settings.name = 'Non-Color'
        # The channels are separate masks, so alpha must not scale them.
        image.alpha_mode = 'CHANNEL_PACKED'
        x, y = shader.location.x - 900, shader.location.y - 1100

        def node(kind, column, row, label=None):
            created = tree.nodes.new(kind)
            created.location = (x + column * 200, y - row * 180)
            if label:
                created.label = label
            return created

        def math(operation, first, second, column, row, label=None):
            created = node('ShaderNodeMath', column, row, label)
            created.operation = operation
            for socket, value in zip(created.inputs, (first, second)):
                if isinstance(value, (int, float)):
                    socket.default_value = value
                else:
                    tree.links.new(value, socket)
            return created.outputs['Value']

        texture = node('ShaderNodeTexImage', 0, 0, "Source cloth mask (blue), metal (green)")
        texture.image = image
        base = shader.inputs['Base Color']
        albedo = base.links[0].from_node if base.is_linked else None
        if albedo is not None and albedo.type == 'TEX_IMAGE' and albedo.inputs['Vector'].is_linked:
            tree.links.new(albedo.inputs['Vector'].links[0].from_socket, texture.inputs['Vector'])
        channels = node('ShaderNodeSeparateColor', 1, 0)
        tree.links.new(texture.outputs['Color'], channels.inputs['Color'])
        cloth = math('MULTIPLY', channels.outputs['Blue'],
                     math('SUBTRACT', 1.0, channels.outputs['Green'], 2, 1), 3, 0, "Cloth")
        tree.links.new(math('MULTIPLY', math('SUBTRACT', 1.0, cloth, 4, 1), PLAIN_SPECULAR, 5, 1,
                            "No gloss on cloth"), shader.inputs['Specular IOR Level'])
        tree.links.new(cloth, shader.inputs['Sheen Weight'])
        roughness = shader.inputs['Roughness']
        if roughness.is_linked:
            tree.links.new(roughness.links[0].from_socket, shader.inputs['Sheen Roughness'])
        else:
            shader.inputs['Sheen Roughness'].default_value = roughness.default_value

        tint = source.get("VectorParams", {}).get("g_flSheenTintColor", (1.0, 1.0, 1.0))[:3]
        scale = source.get("FloatParams", {}).get("g_flSheenScale", 0.667)
        root = node('ShaderNodeVectorMath', 2, 3, "sqrt(albedo)")
        root.operation = 'POWER'
        root.inputs[1].default_value = (0.5, 0.5, 0.5)
        if base.is_linked:
            tree.links.new(base.links[0].from_socket, root.inputs[0])
        else:
            root.inputs[0].default_value = tuple(base.default_value)[:3]
        tinted = node('ShaderNodeVectorMath', 3, 3, "Sheen tint and scale")
        tinted.operation = 'MULTIPLY'
        tinted.inputs[1].default_value = tuple(component * scale for component in tint)
        tree.links.new(root.outputs['Vector'], tinted.inputs[0])
        limited = node('ShaderNodeVectorMath', 4, 3)
        limited.operation = 'MINIMUM'
        limited.inputs[1].default_value = (1.0, 1.0, 1.0)
        tree.links.new(tinted.outputs['Vector'], limited.inputs[0])
        tree.links.new(limited.outputs['Vector'], shader.inputs['Sheen Tint'])
        material["mvm_cloth"] = "Source cloth sheen"
        adjusted += 1
    return adjusted
