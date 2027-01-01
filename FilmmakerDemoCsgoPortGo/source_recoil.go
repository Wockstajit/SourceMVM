package main

import (
	"math"

	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"
)

// recoilSnap is the recoil a CS:GO demo records on every packet: where the aim has climbed to, how
// fast it climbs, and the kick of the view. Without it a CS2 weapon model fires but stays level.
type recoilSnap struct {
	aim, aimVel, view [3]float32
}

func readRecoil(entity st3.Entity) recoilSnap {
	read := func(name string) [3]float32 {
		value, _ := entity.PropertyValue("localdata.m_Local." + name)
		return [3]float32{float32(value.VectorVal.X), float32(value.VectorVal.Y), float32(value.VectorVal.Z)}
	}
	return recoilSnap{aim: read("m_aimPunchAngle"), aimVel: read("m_aimPunchAngleVel"), view: read("m_viewPunchAngle")}
}

func angleLength(a [3]float32) float64 {
	return math.Sqrt(float64(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]))
}

// kicks reports what starts anew at r. A CS2 demo stores recoil once per shot, and the client lets
// it climb and settle from there by the same rules as CS:GO, so the recorded decay is left out.
func (r recoilSnap) kicks(before recoilSnap) (aim, view bool) {
	moved := angleLength([3]float32{r.aim[0] - before.aim[0], r.aim[1] - before.aim[1], r.aim[2] - before.aim[2]})
	aim = angleLength(r.aimVel) > angleLength(before.aimVel)+0.25 ||
		moved > angleLength(before.aimVel)*0.1+0.3 ||
		(r.aim == [3]float32{} && r.aimVel == [3]float32{} && (before.aim != r.aim || before.aimVel != r.aimVel))
	view = angleLength(r.view) > angleLength(before.view)+0.03 ||
		(r.view == [3]float32{} && before.view != r.view)
	return aim, view
}
