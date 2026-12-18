package main

import (
	"math"
	"testing"

	st "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables"
)

type cellFixture struct {
	st.Entity
	fields map[string]any
}

func (cellFixture) ID() int        { return 23 }
func (cellFixture) SerialNum() int { return 8 }
func (e cellFixture) PropertyValue(name string) (st.PropertyValue, bool) {
	value, ok := e.fields[name]
	return st.PropertyValue{Any: value}, ok
}

func TestFireCells(t *testing.T) {
	e := cellFixture{fields: map[string]any{
		"m_fireCount":           int32(4),
		"m_bFireIsBurning.0000": false,
		"m_firePositions.0000":  []float32{9, 2, 3},
		"m_bFireIsBurning.0001": true,
		"m_firePositions.0001":  []float32{1, 2, 3},
		"m_bFireIsBurning.0002": true,
		"m_firePositions.0002":  [3]float32{float32(math.NaN()), 2, 3},
		"m_bFireIsBurning.0003": true,
	}}
	cells := fireCells(e)
	if len(cells) != 1 || cells[0].ID != "23-8-1" || cells[0].Position != [3]float32{1, 2, 3} {
		t.Fatalf("expected only the active finite slot, got %v", cells)
	}
	for _, count := range []any{nil, int32(-1), int32(65)} {
		e.fields["m_fireCount"] = count
		if len(fireCells(e)) != 0 {
			t.Fatalf("accepted invalid count %v", count)
		}
	}
}

func TestBreakableState(t *testing.T) {
	track := propTrack{}
	track.append(propChange{Tick: 27})
	track.append(propChange{Tick: 28})
	track.append(propChange{Tick: 30, Hidden: true})
	track.append(propChange{Tick: 30, Hidden: true, Position: [3]float64{1, 2, 3}})
	if len(track.Changes) != 2 || !track.Changes[1].Hidden || track.Changes[1].Position[0] != 1 {
		t.Fatal(track.Changes)
	}
}
