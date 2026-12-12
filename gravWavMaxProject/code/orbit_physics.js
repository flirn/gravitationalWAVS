inlets = 1;
outlets = 3; 
// Outlet 0: [azimuth, elevation, distance] für SPAT5 (/source/1/aed)
// Outlet 1: [angularVelocity, normalizedRadius, tiltEnergy] für Klangsynthese / Doppler / Filter
// Outlet 2: [rawYaw, rawPitch, rawRoll] (falls du zusätzlich direkte Handwinkel brauchst)

// --- ZUSTANDSVARIABLEN ---
var qCurrent = [0, 0, 0, 1];     // Aktuelles Quaternion [x, y, z, w]
var qZeroInv = [0, 0, 0, 1];     // Invertierter Nullpunkt
var qSmoothed = [0, 0, 0, 1];    // Gedämpfte Handorientierung

// --- ORBITALPHYSIK-ZUSTAND ---
var orbitAngle = 0.0;            // Aktueller Azimuth-Winkel im Orbit (Grad, -180 bis 180)
var angularVel = 0.0;            // Aktuelle Winkelgeschwindigkeit (Grad pro Frame)
var currentRadius = 2.0;         // Aktuelle Distanz zum Zentrum in Metern (SPAT5)
var currentElev = 0.0;           // Aktuelle Höhe in Grad (-45 bis +75)

// --- TUNING-PARAMETER (über Messages in Max anpassbar) ---
var handInertia = 0.85;          // Trägheit der Handbewegung (0.0 - 0.98)
var orbitFriction = 0.985;       // Schwung-Erhalt des Orbits (0.95 = bremst schnell, 0.995 = kreist lange)
var torqueGain = 0.35;           // Wie stark seitliches Kippen (Roll) den Orbit anschiebt
var keplerFactor = 1.4;          // Beschleunigung bei kleinem Radius (Kepler-Effekt)
var minRadius = 0.45;            // Ereignishorizont (minimale Distanz in m)
var maxRadius = 4.5;             // Äußerer Orbit (maximale Distanz in m)

// Eingehende OSC-Listen vom [route /imu/quat /imu/reset]
function list(x, y, z, w) {
    qCurrent = [x, y, z, w];
}

// Nullpunkt kalibrieren (via /imu/reset 1 oder Message "calibrate")
function calibrate() {
    qZeroInv = [-qCurrent[0], -qCurrent[1], -qCurrent[2], qCurrent[3]];
    angularVel = 0.0;
    orbitAngle = 0.0;
    post("orbit_physics: Nullpunkt & Orbit kalibriert.\n");
}

function msg_int(v) {
    if (v === 1) calibrate();
}

// Live-Feintuning über Max-Messages (z.B. [set_friction 0.99])
function set_friction(v)  { orbitFriction = Math.max(0.8, Math.min(0.999, v)); }
function set_torque(v)    { torqueGain = Math.max(0.0, Math.min(2.0, v)); }
function set_inertia(v)   { handInertia = Math.max(0.0, Math.min(0.98, v)); }

// --- QUATERNION-MATHEMATIK ---
function quatMultiply(a, b) {
    return [
        a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1],
        a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0],
        a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3],
        a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2]
    ];
}

function quatLerp(q1, q2, t) {
    var dot = q1[0]*q2[0] + q1[1]*q2[1] + q1[2]*q2[2] + q1[3]*q2[3];
    var sign = dot < 0 ? -1 : 1;
    var res = [
        q1[0] + t * (sign * q2[0] - q1[0]),
        q1[1] + t * (sign * q2[1] - q1[1]),
        q1[2] + t * (sign * q2[2] - q1[2]),
        q1[3] + t * (sign * q2[3] - q1[3])
    ];
    var len = Math.sqrt(res[0]*res[0] + res[1]*res[1] + res[2]*res[2] + res[3]*res[3]);
    return [res[0]/len, res[1]/len, res[2]/len, res[3]/len];
}

function clamp(val, min, max) {
    return Math.max(min, Math.min(max, val));
}

// --- PHYSIK-LOOP (100 Hz via [qmetro 10]) ---
function bang() {
    // 1. Relative Handorientierung zum Nullpunkt & Trägheitsglättung
    var qRel = quatMultiply(qZeroInv, qCurrent);
    qSmoothed = quatLerp(qSmoothed, qRel, 1.0 - handInertia);

    var x = qSmoothed[0], y = qSmoothed[1], z = qSmoothed[2], w = qSmoothed[3];

    // 2. Euler-Winkel in Grad extrahieren
    var sinr_cosp = 2 * (w * x + y * z);
    var cosr_cosp = 1 - 2 * (x * x + y * y);
    var roll = Math.atan2(sinr_cosp, cosr_cosp) * (180 / Math.PI);

    var sinp = 2 * (w * y - z * x);
    var pitch = (Math.abs(sinp) >= 1 ? (sinp >= 0 ? 90 : -90) : Math.asin(sinp) * (180 / Math.PI));

    var siny_cosp = 2 * (w * z + x * y);
    var cosy_cosp = 1 - 2 * (y * y + z * z);
    var yaw = Math.atan2(siny_cosp, cosy_cosp) * (180 / Math.PI);

    // 3. Deadzone gegen leichtes Zittern der Hand (±3 Grad)
    var activeRoll  = Math.abs(roll)  < 3.0 ? 0.0 : roll;
    var activePitch = Math.abs(pitch) < 3.0 ? 0.0 : pitch;

    // 4. Pitch steuert den Bahnradius (Nach vorne kippen = näher ans Schwarze Loch)
    // Pitch -60° (vorne) -> minRadius | Pitch +60° (zurück) -> maxRadius
    var pitchNorm = clamp((activePitch + 60.0) / 120.0, 0.0, 1.0);
    var targetRadius = minRadius + pitchNorm * (maxRadius - minRadius);
    currentRadius += (targetRadius - currentRadius) * 0.08; // Weiche Radius-Trägheit

    // 5. Roll (seitliches Neigen) gibt Drehimpuls auf den Orbit + Kepler-Beschleunigung innen
    var proximityBoost = 1.0 + keplerFactor * (1.0 - pitchNorm);
    var torque = (activeRoll / 45.0) * torqueGain * proximityBoost;
    angularVel = (angularVel + torque) * orbitFriction;

    // Winkel integrieren und sauber auf [-180, 180] halten
    orbitAngle += angularVel;
    while (orbitAngle > 180.0)  orbitAngle -= 360.0;
    while (orbitAngle < -180.0) orbitAngle += 360.0;

    // 6. Elevation koppelt leicht an den Radius (innen steigt die Bahn leicht an) + direkte Handhöhe
    var targetElev = clamp((-activePitch * 0.5) + ((1.0 - pitchNorm) * 25.0), -30.0, 75.0);
    currentElev += (targetElev - currentElev) * 0.08;

    // 7. Ausgaben an Max senden
    var tiltEnergy = clamp((Math.abs(activeRoll) + Math.abs(activePitch)) / 90.0, 0.0, 1.0);

    outlet(2, [yaw, pitch, roll]);
    outlet(1, [angularVel, 1.0 - pitchNorm, tiltEnergy]); // 1.0 - pitchNorm = Nähe zum Zentrum (0..1)
    outlet(0, [orbitAngle, currentElev, currentRadius]);
}
