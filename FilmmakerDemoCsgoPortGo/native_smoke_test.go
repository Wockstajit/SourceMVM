package main

import "testing"

func TestFindNativeSmokeOnRemadeFloor(t *testing.T) {
	recorded := [3]float32{-563.1875, -956.3125, 1616.03125}
	remake := nativeSmoke{origin: [3]float32{-563.2, -956.3125, 1614.03125}}
	otherWall := nativeSmoke{origin: [3]float32{-560, -956.3125, 1616.03125}}
	otherFloor := nativeSmoke{origin: [3]float32{-563.1875, -956.3125, 1602.03125}}
	tracks := []nativeSmoke{otherWall, otherFloor, remake}
	if got := findNativeSmoke(tracks, recorded); got != &tracks[2] {
		t.Fatalf("expected the native track at the remake floor height, got %v", got)
	}
	if got := findNativeSmoke(tracks[:2], recorded); got != nil {
		t.Fatalf("accepted a smoke from a different wall or floor: %v", got)
	}
}
