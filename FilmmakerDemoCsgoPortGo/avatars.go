package main

import (
	"bytes"
	"image"
	"image/png"
	"strconv"

	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

const legacyAvatarSize = 64

func buildAvatarTable(players []playerMeta) []*msg.CDemoStringTablesItemsT {
	var entries []*msg.CDemoStringTablesItemsT
	for _, player := range players {
		if len(player.avatarRGB) != legacyAvatarSize*legacyAvatarSize*3 {
			continue
		}
		portrait := image.NewNRGBA(image.Rect(0, 0, legacyAvatarSize, legacyAvatarSize))
		for channel := 0; channel < len(player.avatarRGB); channel += 3 {
			pixel := channel / 3 * 4
			copy(portrait.Pix[pixel:pixel+3], player.avatarRGB[channel:channel+3])
			portrait.Pix[pixel+3] = 255
		}
		var pngBytes bytes.Buffer
		if err := png.Encode(&pngBytes, portrait); err != nil {
			continue
		}
		if len(entries) == 0 {
			// Valve reserves override index zero.
			entries = append(entries, &msg.CDemoStringTablesItemsT{Str: proto.String("0")})
		}
		entries = append(entries, &msg.CDemoStringTablesItemsT{
			Str:  proto.String(strconv.FormatUint(player.steamID, 10)),
			Data: pngBytes.Bytes(),
		})
	}
	return entries
}
