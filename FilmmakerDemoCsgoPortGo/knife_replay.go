package main

import (
	"slices"

	constants3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/constants"
	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"
)

// CS2 WeaponGameplayAnimState values for knives.
type knifeAnimation uint32

const (
	knifePrimaryHit    knifeAnimation = 500
	knifePrimaryMiss   knifeAnimation = 501
	knifeSecondaryHit  knifeAnimation = 502
	knifeSecondaryMiss knifeAnimation = 503
	knifePrimaryStab   knifeAnimation = 504
	knifeSecondaryStab knifeAnimation = 505
)

type knifeAttack struct {
	slot         int
	weaponIndex  int32
	weaponSerial int32
	animation    knifeAnimation
}

func knifeMissAnimation(secondary bool) knifeAnimation {
	if secondary {
		return knifeSecondaryMiss
	}
	return knifePrimaryMiss
}

func knifeHitAnimation(secondary bool) knifeAnimation {
	if secondary {
		return knifeSecondaryHit
	}
	return knifePrimaryHit
}

func mergeKnifeAttack(attacks []knifeAttack, recorded knifeAttack) []knifeAttack {
	// The same attack can arrive in both the viewmodel and weapon_fire.
	i := slices.IndexFunc(attacks, func(event knifeAttack) bool {
		return event.slot == recorded.slot && event.weaponIndex == recorded.weaponIndex && event.weaponSerial == recorded.weaponSerial
	})
	if i >= 0 {
		attacks[i] = recorded
		return attacks
	}
	return append(attacks, recorded)
}

type sourceKnifeViewModel struct {
	handle, weaponHandle int
	definition           int
	sequence, parity     int
}

func readSourceKnifeViewModel(entities map[int]st3.Entity, player, knife st3.Entity, definition int) sourceKnifeViewModel {
	models, ok := player.PropertyValue("m_hViewModel")
	if !ok || len(models.ArrayVal) == 0 {
		return sourceKnifeViewModel{}
	}
	handle := models.ArrayVal[0].IntVal
	model := entities[handle&constants3.EntityHandleIndexMask]
	if model == nil || handle>>constants3.MaxEdictBits != model.SerialNum() {
		return sourceKnifeViewModel{}
	}
	weapon, _ := model.PropertyValue("m_hWeapon")
	if weapon.IntVal&constants3.EntityHandleIndexMask != knife.ID() ||
		weapon.IntVal>>constants3.MaxEdictBits != knife.SerialNum() {
		return sourceKnifeViewModel{}
	}
	sequence, hasSequence := model.PropertyValue("m_nSequence")
	parity, hasParity := model.PropertyValue("m_nAnimationParity")
	if !hasSequence || !hasParity {
		return sourceKnifeViewModel{}
	}
	return sourceKnifeViewModel{handle, weapon.IntVal, definition, sequence.IntVal, parity.IntVal}
}

func (current sourceKnifeViewModel) attackSince(prior sourceKnifeViewModel) knifeAnimation {
	if current == prior || current.handle != prior.handle || current.weaponHandle != prior.weaponHandle ||
		current.definition != prior.definition {
		return 0
	}
	// GOTV can advance the viewmodel without sending weapon_fire, including right-click misses.
	return sourceKnifeSequenceAnimation(current.definition, current.sequence)
}

func sourceKnifeSequenceAnimation(definition, sequence int) knifeAnimation {
	// Normalize the CS:GO model's attack sequences to the standard knife layout.
	switch definition {
	case 42, 59, 500, 505, 506, 507, 508, 509: // stock, Bayonet, Flip, Gut, Karambit, M9, Huntsman
	case 515: // Butterfly has an extra draw sequence.
		sequence--
	case 514: // Bowie has one idle sequence.
		if sequence < 2 {
			return 0
		}
		sequence++
	case 512: // Falchion has one idle and two heavy miss sequences.
		switch {
		case sequence < 2:
			return 0
		case sequence < 8:
			sequence++
		case sequence == 8:
			sequence = 9
		}
	case 516: // Shadow Daggers use a separate sequence layout.
		switch sequence {
		case 2, 3, 4, 5, 6:
			return knifePrimaryMiss
		case 7, 8:
			return knifePrimaryHit
		case 9, 10:
			return knifePrimaryStab
		case 11, 12:
			return knifeSecondaryMiss
		case 13:
			return knifeSecondaryHit
		case 14:
			return knifeSecondaryStab
		}
		return 0
	default:
		return 0
	}
	switch sequence {
	case 3, 4:
		return knifePrimaryMiss
	case 5, 6:
		return knifePrimaryHit
	case 7, 8:
		return knifePrimaryStab
	case 9:
		return knifeSecondaryMiss
	case 10:
		return knifeSecondaryHit
	case 11:
		return knifeSecondaryStab
	default:
		return 0
	}
}
