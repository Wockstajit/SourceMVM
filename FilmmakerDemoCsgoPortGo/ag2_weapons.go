package main

// Weapon categories of the player animation graph.
const (
	weaponKnife   = 1
	weaponPistol  = 2
	weaponLong    = 3 // rifles, shotguns, machine guns and most submachine guns
	weaponGrenade = 4
	weaponC4      = 5
)

// weaponPose says how a player holds one weapon.
type weaponPose struct {
	clip         string // the weapon's name in clip names, as in "reload_ak"
	moves        string // the set of walking, running and jumping clips
	category, id uint8  // the weapon as the aim task counts it
	snap         uint8  // how the free hand follows the weapon
	molotov      bool
}

// By item definition index. The aim numbers are those of recorded CS2 matches.
var weaponPoses = map[int]weaponPose{
	1:  {clip: "deagle", category: weaponPistol, snap: 1},
	2:  {clip: "elite", category: weaponPistol, snap: 1},
	3:  {clip: "fiveseven", category: weaponPistol, snap: 1},
	4:  {clip: "glock", category: weaponPistol, snap: 1},
	30: {clip: "tec9", category: weaponPistol, id: 10, snap: 1},
	31: {clip: "taser", category: weaponPistol, snap: 1},
	32: {clip: "hkp", category: weaponPistol, snap: 1},
	36: {clip: "p250", category: weaponPistol, snap: 1},
	61: {clip: "usp", category: weaponPistol, snap: 1},
	63: {clip: "cz75a", category: weaponPistol, snap: 1},
	64: {clip: "revolver", category: weaponPistol, snap: 1},

	17: {clip: "mac10", moves: "rifle", category: weaponPistol, snap: 1},
	33: {clip: "mp7", moves: "rifle", category: weaponPistol, snap: 1},
	23: {clip: "mp5sd", category: weaponLong, id: 1, snap: 1},
	34: {clip: "mp9", category: weaponLong, id: 2, snap: 1},
	19: {clip: "p90", category: weaponLong, id: 3, snap: 1},
	26: {clip: "bizon", category: weaponLong, id: 4, snap: 1},
	29: {clip: "sawedoff", category: weaponLong, id: 5, snap: 1},
	27: {clip: "mag7", category: weaponLong, id: 6, snap: 1},
	10: {clip: "famas", category: weaponLong, id: 7, snap: 1},
	14: {clip: "m249", category: weaponLong, id: 8, snap: 1},
	28: {clip: "negev", category: weaponLong, id: 8, snap: 1},
	24: {clip: "ump45", category: weaponLong, id: 11, snap: 1},
	25: {clip: "xm1014", category: weaponLong, id: 12, snap: 1},
	35: {clip: "nova", category: weaponLong, id: 12, snap: 1},
	9:  {clip: "awp", category: weaponLong, id: 13, snap: 1},
	40: {clip: "ssg08", category: weaponLong, id: 13, snap: 1},
	11: {clip: "g3sg1", category: weaponLong, id: 14, snap: 1},
	38: {clip: "scar20", category: weaponLong, id: 14, snap: 1},
	7:  {clip: "ak", category: weaponLong, id: 15, snap: 1},
	16: {clip: "m4a4", category: weaponLong, id: 16, snap: 1},
	60: {clip: "m4a1s", category: weaponLong, id: 16, snap: 1},
	39: {clip: "sg556", category: weaponLong, id: 17, snap: 1},
	8:  {clip: "aug", category: weaponLong, id: 18, snap: 1},
	13: {clip: "galilar", category: weaponLong, id: 19, snap: 1},

	43: {clip: "grenade", category: weaponGrenade},
	44: {clip: "grenade", category: weaponGrenade},
	45: {clip: "grenade", category: weaponGrenade},
	47: {clip: "grenade", category: weaponGrenade},
	46: {clip: "molotov", category: weaponGrenade, snap: 2, molotov: true},
	48: {clip: "molotov", category: weaponGrenade, snap: 2, molotov: true},
	49: {clip: "c4", category: weaponC4, id: 9, snap: 1},

	500: {clip: "bayonet", category: weaponKnife},
	503: {clip: "css", category: weaponKnife},
	505: {clip: "flip", category: weaponKnife},
	506: {clip: "gut", category: weaponKnife},
	507: {clip: "karambit", category: weaponKnife},
	508: {clip: "m9", category: weaponKnife},
	509: {clip: "tactical", category: weaponKnife},
	512: {clip: "falchion", category: weaponKnife},
	514: {clip: "bowie", category: weaponKnife},
	515: {clip: "butterfly", category: weaponKnife},
	516: {clip: "push", category: weaponKnife, snap: 3},
	517: {clip: "cord", category: weaponKnife},
	518: {clip: "canis", category: weaponKnife},
	519: {clip: "ursus", category: weaponKnife},
	520: {clip: "navaja", category: weaponKnife},
	521: {clip: "outdoor", category: weaponKnife},
	522: {clip: "stiletto", category: weaponKnife},
	523: {clip: "talon", category: weaponKnife},
	525: {clip: "skeleton", category: weaponKnife},
	526: {clip: "kukri", category: weaponKnife},
}

func poseOfWeapon(weapon weaponSnap, team int) weaponPose {
	pose, ok := weaponPoses[weapon.weaponDef]
	if !ok {
		pose = weaponPose{clip: "default_t", category: weaponKnife}
		const counterTerrorists = 3
		if team == counterTerrorists {
			pose.clip = "default_ct"
		}
	}
	if pose.moves == "" {
		switch pose.category {
		case weaponPistol, weaponC4:
			pose.moves = "pistol"
		case weaponLong:
			pose.moves = "rifle"
		default:
			pose.moves = "knife"
		}
	}
	return pose
}
