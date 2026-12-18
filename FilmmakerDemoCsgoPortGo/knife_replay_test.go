package main

import "testing"

func TestSourceKnifeSequenceAnimation(t *testing.T) {
	for _, tc := range []struct {
		name                 string
		definition, sequence int
		want                 knifeAnimation
	}{
		{"stock slash miss", 42, 3, knifePrimaryMiss},
		{"stock slash hit", 59, 5, knifePrimaryHit},
		{"M9 stab miss", 508, 9, knifeSecondaryMiss},
		{"Karambit stab hit", 507, 10, knifeSecondaryHit},
		{"Bayonet backstab", 500, 11, knifeSecondaryStab},
		{"Butterfly slash miss", 515, 4, knifePrimaryMiss},
		{"Butterfly stab miss", 515, 10, knifeSecondaryMiss},
		{"Butterfly inspect", 515, 13, 0},
		{"Bowie stab miss", 514, 8, knifeSecondaryMiss},
		{"Bowie idle", 514, 1, 0},
		{"Falchion second stab miss", 512, 9, knifeSecondaryMiss},
		{"Daggers slash hit", 516, 7, knifePrimaryHit},
		{"Daggers stab miss", 516, 12, knifeSecondaryMiss},
		{"unrecognized source model", 1, 9, 0},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if got := sourceKnifeSequenceAnimation(tc.definition, tc.sequence); got != tc.want {
				t.Fatalf("animation = %d, want %d", got, tc.want)
			}
		})
	}
}

func TestSourceKnifeAttackRequiresNewAnimation(t *testing.T) {
	before := sourceKnifeViewModel{handle: 17, weaponHandle: 41, definition: 515, sequence: 10, parity: 7}
	after := before
	after.parity = 0
	if got := after.attackSince(before); got != knifeSecondaryMiss {
		t.Fatalf("repeated stab with wrapped animation parity = %d, want %d", got, knifeSecondaryMiss)
	}
	if got := after.attackSince(after); got != 0 {
		t.Fatalf("unchanged animation replayed as %d", got)
	}
	after.weaponHandle++
	if got := after.attackSince(before); got != 0 {
		t.Fatalf("switching weapons replayed animation %d", got)
	}
}
