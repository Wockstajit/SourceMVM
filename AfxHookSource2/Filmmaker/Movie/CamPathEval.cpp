#include "CamPathEval.h"
#include "CamPathTimingMath.h"

#include "../../../Shared/CamPath.h"   // CamPath / CamPathValue / QEulerAngles (+ g_CamPath)
#include "../../../Shared/AfxConsole.h"

#include <algorithm>
#include <cmath>

// Owned by main.cpp; shared with the mirv_campath console command and the
// in-world keyframe drawer. While the marker system is active it drives this.
extern CamPath g_CamPath;

namespace Filmmaker {

namespace {
	constexpr double kEps = 1e-3;          // min synthetic step (keeps the map strictly increasing)
	constexpr double kConstSpeed = 300.0;  // units/sec at 1.0x for Constant mode
	constexpr double kSegBase = 1.0;       // seconds per segment at 1.0x for Per-Segment

	// Settings ints mirror the CameraPath enums (see PathSettings).
	constexpr int kSpeedConstant = 1;
	constexpr int kSpeedPerSegment = 2;
	constexpr int kInterpSmooth = 1;

	// Ease a normalized progress p in [0,1]. Monotonic in [0,1], so it warps only
	// the TIMING along the segment, never the geometry.
	double ApplyEase(Ease e, double p) {
		if (p < 0.0) p = 0.0; else if (p > 1.0) p = 1.0;
		switch (e) {
		case Ease::In:    return p * p;                       // slow-in
		case Ease::Out:   return 1.0 - (1.0 - p) * (1.0 - p); // slow-out
		case Ease::InOut: return p * p * (3.0 - 2.0 * p);     // smoothstep
		default:          return p;
		}
	}
}

void CamPathEval::UsePrivatePath() {
	if (!m_own) m_own = std::make_shared<CamPath>();
}

CamPath& CamPathEval::Path() const {
	return m_own ? *m_own : g_CamPath;
}

void CamPathEval::Rebuild(const CamMarkers& mk, const PathSettings& st) {
	CamPath& path = Path();
	path.Enabled_set(false);
	path.Clear();

	const int n = mk.Count();
	const bool wantCubic = (st.interp == kInterpSmooth);
	const bool cubicOk = wantCubic && n >= 3;
	m_smoothProgress = wantCubic && n == 2;
	m_smoothPace = cubicOk;
	m_paceSlopes.clear();
	const CamPath::DoubleInterp di = cubicOk ? CamPath::DI_CUBIC : CamPath::DI_LINEAR;
	const CamPath::QuaternionInterp qi = cubicOk ? CamPath::QI_SCUBIC : CamPath::QI_SLINEAR;
	path.PositionInterpMethod_set(di);
	path.RotationInterpMethod_set(qi);
	path.FovInterpMethod_set(di);

	m_duration = 0.0;
	m_keyT.assign(n, 0.0);
	m_shapeS.assign(n, 0.0);
	if (n == 0) return;

	// TWO SEPARATE axes (the key to keeping the curve shape independent of speed):
	//  * m_shapeS[i] = cumulative CHORD LENGTH. g_CamPath is keyed by THIS, so the
	//    spline tangents depend only on marker POSITIONS, never on speed.
	//  * m_keyT[i]   = cumulative TIMING from the speed mode (Freeze pacing only;
	//    in Live mode the demo's marker times are authoritative).
	double t = 0.0; // timing axis
	double s = 0.0; // shape axis
	for (int i = 0; i < n; ++i) {
		if (i > 0) {
			const CamMarker& a = mk.At(i - 1); // source marker owns this segment
			const CamMarker& b = mk.At(i);

			double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
			double chord = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (chord < kEps) chord = kEps; // coincident markers -> tiny step, keep ordered
			s += chord;

			double dt = kEps;
			switch (st.speedMode) {
			case kSpeedConstant: {
				double mul = (st.constSpeed > 0.05f) ? st.constSpeed : 0.05;
				dt = chord / (kConstSpeed * mul);
				if (dt < kEps) dt = kEps;
				break;
			}
			case kSpeedPerSegment: {
				float mul = (a.speedMul > 0.05f) ? a.speedMul : 0.05f;
				dt = kSegBase / mul; // 0.2x -> 5x longer (slower)
				break;
			}
			default: { // Manual
				dt = std::fabs(b.time - a.time);
				if (dt < kEps) dt = kEps;
				break;
			}
			}
			t += dt;
		}
		m_keyT[i] = t;
		m_shapeS[i] = s;
		const CamMarker& m = mk.At(i);
		CamPathValue v(m.x, m.y, m.z, m.pitch, m.yaw, m.roll, m.fov);
		v.Selected = false; // Clear() only fully empties when nothing is Selected
		path.Add(s, v); // key by SHAPE so the curve never moves when speed changes
	}
	m_duration = t;
	if (m_smoothPace) m_paceSlopes = CamPathPchipSlopes(m_keyT, m_shapeS);
	// Markers carrying the graph's handles are flown along the graph's curves (EvalSegP).
	m_curves = false;
	for (int i = 0; i < n && !m_curves; ++i) m_curves = mk.At(i).HasCurve();
}

bool CamPathEval::EvalCurves(const CamMarkers& mk, int seg, double p, Pose& out) const {
	// THE GRAPH'S CURVES, EXACTLY (CurvePoseBetween: the per-channel Bezier segments the graph
	// draws, in TICK space). The segment's progress maps linearly onto its ticks, so a speed mode
	// still paces the segment and a marker's ease still warps it, but the SHAPE in time is the
	// graph's.
	const CamMarker& a = mk.At(seg);
	const CamMarker& b = mk.At(seg + 1);
	double v[7];
	CurvePoseBetween(a, b, (double)a.tick + p * (double)(b.tick - a.tick), v);
	out.x = v[0]; out.y = v[1]; out.z = v[2];
	out.pitch = v[3]; out.yaw = v[4]; out.roll = v[5]; out.fov = v[6];
	out.valid = true;
	return true;
}

bool CamPathEval::CurvePointAtSegment(const CamMarkers& mk, int seg, double p, double outPos[3]) const {
	const int n = mk.Count();
	if (!m_curves || n < 2 || seg < 0 || seg > n - 2)
		return false;
	if (p < 0.0) p = 0.0; else if (p > 1.0) p = 1.0;
	const CamMarker& a = mk.At(seg);
	const CamMarker& b = mk.At(seg + 1);
	const double tick = (double)a.tick + p * (double)(b.tick - a.tick);
	outPos[0] = GraphCurve::SegmentValue((double)a.tick, a.x, a.out[0], (double)b.tick, b.x, b.in[0], tick);
	outPos[1] = GraphCurve::SegmentValue((double)a.tick, a.y, a.out[1], (double)b.tick, b.y, b.in[1], tick);
	outPos[2] = GraphCurve::SegmentValue((double)a.tick, a.z, a.out[2], (double)b.tick, b.z, b.in[2], tick);
	return true;
}

bool CamPathEval::CurvePointAtShape(const CamMarkers& mk, double s, double outPos[3]) const {
	const int n = mk.Count();
	if (!m_curves || n < 2 || (int)m_shapeS.size() != n)
		return false;
	auto it = std::upper_bound(m_shapeS.begin() + 1, m_shapeS.begin() + (n - 1), s);
	const int seg = (int)(it - m_shapeS.begin()) - 1;
	const double s0 = m_shapeS[seg], s1 = m_shapeS[seg + 1];
	double p = (s1 > s0) ? (s - s0) / (s1 - s0) : 1.0;
	return CurvePointAtSegment(mk, seg, p, outPos);
}

bool CamPathEval::CanEval() const {
	return Path().CanEval();
}

CamPathEval::Pose CamPathEval::EvalSegP(const CamMarkers& mk, int seg, double p) const {
	Pose out;
	const int n = mk.Count();
	if (n < 2 || (int)m_shapeS.size() != n)
		return out;
	if (seg < 0) seg = 0; else if (seg > n - 2) seg = n - 2;
	if (p < 0.0) p = 0.0; else if (p > 1.0) p = 1.0;
	out.seg = seg;
	out.p = p;

	// Ease the progress (timing only), then project onto the fixed shape axis.
	double pe = ApplyEase(mk.At(seg).ease, p);
	if (m_curves) {
		EvalCurves(mk, seg, pe, out);
		return out;
	}
	if (m_smoothProgress) pe = pe * pe * (3.0 - 2.0 * pe);
	// Smooth with 3+ keys: the time-to-shape mapping is a monotone cubic through every marker, so
	// the camera's speed flows through the keys; Linear keeps the per-segment linear pacing.
	const double s = (m_smoothPace && (int)m_paceSlopes.size() == n && (int)m_keyT.size() == n)
		? CamPathPchipAt(m_keyT, m_shapeS, m_paceSlopes, seg, pe)
		: m_shapeS[seg] + pe * (m_shapeS[seg + 1] - m_shapeS[seg]);

	CamPath& path = Path();
	if (path.CanEval() && path.GetLowerBound() <= s && s <= path.GetUpperBound()) {
		CamPathValue v = path.Eval(s);
		QEulerAngles ang = v.R.ToQREulerAngles().ToQEulerAngles();
		out.x = v.X; out.y = v.Y; out.z = v.Z;
		out.pitch = ang.Pitch; out.yaw = ang.Yaw; out.roll = ang.Roll;
		out.fov = v.Fov;
		out.valid = true;
	}
	return out;
}

CamPathEval::Pose CamPathEval::EvalAtTiming(const CamMarkers& mk, double t) const {
	const int n = mk.Count();
	if (n < 2 || m_duration <= 0.0 || (int)m_keyT.size() != n)
		return Pose{};
	if (t < 0.0) t = 0.0; else if (t > m_duration) t = m_duration;
	auto it = std::upper_bound(m_keyT.begin() + 1, m_keyT.begin() + (n - 1), t);
	const int seg = (int)(it - m_keyT.begin()) - 1;
	const double la = m_keyT[seg], lb = m_keyT[seg + 1];
	const double p = (lb > la) ? (t - la) / (lb - la) : 1.0;
	return EvalSegP(mk, seg, p);
}

CamPathEval::Pose CamPathEval::EvalAtDemoTime(const CamMarkers& mk, double demoTime) const {
	const int n = mk.Count();
	if (n < 2)
		return Pose{};
	const auto& all = mk.All();
	auto it = std::upper_bound(all.begin() + 1, all.begin() + (n - 1), demoTime,
		[](double val, const CamMarker& m) { return val < m.time; });
	const int seg = (int)(it - all.begin()) - 1;
	const double ta = all[seg].time, tb = all[seg + 1].time;
	const double p = (tb > ta) ? (demoTime - ta) / (tb - ta) : 1.0;
	return EvalSegP(mk, seg, p);
}

CamPathEval::Pose CamPathEval::EvalAtTick(const CamMarkers& mk, double tick) const {
	const int n = mk.Count();
	if (n < 2)
		return Pose{};
	const auto& all = mk.All();
	auto it = std::upper_bound(all.begin() + 1, all.begin() + (n - 1), tick,
		[](double val, const CamMarker& m) { return val < (double)m.tick; });
	const int seg = (int)(it - all.begin()) - 1;
	const double ta = (double)all[seg].tick, tb = (double)all[seg + 1].tick;
	const double p = (tb > ta) ? (tick - ta) / (tb - ta) : 1.0;
	return EvalSegP(mk, seg, p);
}

double CamPathEval::TimingAtTick(const CamMarkers& mk, double tick) const {
	const int n = mk.Count();
	if (n < 2 || (int)m_keyT.size() != n)
		return 0.0;
	const auto& all = mk.All();
	auto it = std::upper_bound(all.begin() + 1, all.begin() + (n - 1), tick,
		[](double val, const CamMarker& m) { return val < (double)m.tick; });
	const int seg = (int)(it - all.begin()) - 1;
	const double ta = (double)all[seg].tick, tb = (double)all[seg + 1].tick;
	double p = (tb > ta) ? (tick - ta) / (tb - ta) : 1.0;
	if (p < 0.0) p = 0.0; else if (p > 1.0) p = 1.0;
	return m_keyT[seg] + p * (m_keyT[seg + 1] - m_keyT[seg]);
}

} // namespace Filmmaker
