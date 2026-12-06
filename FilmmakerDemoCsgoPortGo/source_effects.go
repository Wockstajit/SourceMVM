package main

import (
	"math"
	"math/bits"
	"strings"

	msg3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/msg"
	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"
)

type impactEffect struct {
	origin, start, normal [3]float32
	entity                uint32
	name                  uint32
	magnitude, scale      float32
	relative              bool
}

type sourceEffectSchema struct {
	classBits int
	classID   int
	fields    []*msg3.CSVCMsg_SendTableSendpropT
}

func resolveSourceEffects(tables map[string]*msg3.CSVCMsg_SendTable, classes st3.ServerClasses) sourceEffectSchema {
	class, table := classes.FindByName("CTEEffectDispatch"), tables["DT_EffectData"]
	if class == nil || table == nil {
		return sourceEffectSchema{}
	}
	props := make(map[string]*msg3.CSVCMsg_SendTableSendpropT)
	for _, prop := range table.GetProps() {
		props["m_EffectData."+prop.GetVarName()] = prop
	}
	schema := sourceEffectSchema{classBits: bits.Len(uint(len(classes))), classID: class.ID()}
	for _, name := range class.PropertyEntries() {
		prop := props[name]
		if prop == nil {
			return sourceEffectSchema{}
		}
		schema.fields = append(schema.fields, prop)
	}
	return schema
}

func (r *sourceShotBits) effectFloat(field *msg3.CSVCMsg_SendTableSendpropT) float32 {
	switch {
	case field.GetFlags()&(1<<14) != 0:
		width := 14
		if r.read(1) != 0 {
			width = 11
		}
		if r.read(1) == 0 {
			return 0
		}
		negative := r.read(1) != 0
		value := float32(r.read(width) + 1)
		if negative {
			return -value
		}
		return value
	case field.GetFlags()&(1<<5) != 0:
		negative := r.read(1) != 0
		value := float32(r.read(11)) / 2047
		if negative {
			return -value
		}
		return value
	default:
		return r.readFloat(field)
	}
}

func (r *sourceShotBits) effectVector(field *msg3.CSVCMsg_SendTableSendpropT) [3]float32 {
	x, y := r.effectFloat(field), r.effectFloat(field)
	if field.GetFlags()&(1<<5) == 0 {
		return [3]float32{x, y, r.effectFloat(field)}
	}
	z := float32(math.Sqrt(max(0, 1-float64(x*x+y*y))))
	if r.read(1) != 0 {
		z = -z
	}
	return [3]float32{x, y, z}
}

func (schema sourceEffectSchema) read(packet *msg3.CSVCMsg_TempEntities) []impactEffect {
	if len(schema.fields) == 0 || packet.GetNumEntries() < 0 {
		return nil
	}
	r := sourceShotBits{data: packet.GetEntityData()}
	var effects []impactEffect
	var effect impactEffect
	class := -1
	for i := 0; i < max(1, int(packet.GetNumEntries())) && !r.bad; i++ {
		if r.read(1) != 0 {
			r.read(8)
		}
		if r.read(1) != 0 {
			class = int(r.read(schema.classBits)) - 1
			effect = impactEffect{}
		}
		if class != schema.classID {
			break
		}
		var changed []int
		index := -1
		delta := r.read(1) != 0
		for !r.bad {
			offset := r.nextField(delta)
			if offset == 0xfff {
				break
			}
			index += offset + 1
			if index >= len(schema.fields) {
				r.bad = true
				break
			}
			changed = append(changed, index)
		}
		for _, index := range changed {
			field := schema.fields[index]
			name := field.GetVarName()
			switch field.GetType() {
			case 0:
				value := r.read(int(field.GetNumBits()))
				switch name {
				case "m_iEffectName":
					effect.name = value
				case "entindex":
					effect.entity = value
				case "m_bPositionsAreRelativeToEntity":
					effect.relative = value != 0
				}
			case 1:
				value := r.effectFloat(field)
				switch name {
				case "m_vOrigin.x", "m_vOrigin.y", "m_vOrigin.z":
					effect.origin[name[len(name)-1]-'x'] = value
				case "m_vStart.x", "m_vStart.y", "m_vStart.z":
					effect.start[name[len(name)-1]-'x'] = value
				case "m_flMagnitude":
					effect.magnitude = value
				case "m_flScale":
					effect.scale = value
				}
			case 2:
				value := r.effectVector(field)
				switch name {
				case "m_vNormal":
					effect.normal = value
				}
			default:
				r.bad = true
			}
		}
		if !r.bad {
			effects = append(effects, effect)
		}
	}
	return effects
}

func sourceStringTable(table *msg3.CSVCMsg_CreateStringTable) map[uint32]string {
	if table.GetMaxEntries() <= 0 {
		return nil
	}
	r := sourceShotBits{data: table.GetStringData()}
	if r.read(1) != 0 {
		return nil
	}
	names := make(map[uint32]string)
	width := bits.Len32(uint32(table.GetMaxEntries())) - 1
	index := -1
	var history []string
	for i := int32(0); i < table.GetNumEntries() && !r.bad; i++ {
		index++
		if r.read(1) == 0 {
			index = int(r.read(width))
		}
		var name strings.Builder
		if r.read(1) != 0 {
			if r.read(1) != 0 {
				entry, length := int(r.read(5)), int(r.read(5))
				if entry >= len(history) || length > len(history[entry]) {
					return nil
				}
				name.WriteString(history[entry][:length])
			}
			for !r.bad {
				character := byte(r.read(8))
				if character == 0 {
					break
				}
				name.WriteByte(character)
			}
		}
		text := name.String()
		names[uint32(index)] = text
		if len(history) == 32 {
			history = history[1:]
		}
		history = append(history, text)
		if r.read(1) != 0 {
			skip := int(table.GetUserDataSizeBits())
			if !table.GetUserDataFixedSize() {
				skip = int(r.read(14)) * 8
			}
			r.pos += skip
		}
	}
	return names
}
