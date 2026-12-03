# Proposal: water at the target temperature while the group head warms up

**Status: proposed, not built yet.** This page describes a feature planned for La Simona, the GaggiMate fork tuned on a
Rancilio Silvia. It needs one measurement before it can be built (see [What's needed](#whats-needed-one-measurement)),
and anyone with a single-boiler machine and a thermocouple probe can help. The rest of the fork is described in
[How La Simona keeps a Silvia's boiler steady](boiler-control.md).

## The problem

After switching on from cold, a Silvia's boiler reaches brew temperature in a couple of minutes, but the group head
doesn't. It's a big lump of brass, and it keeps soaking up heat for 10-15 minutes, longer without insulation. Until it
has caught up, water passing through it on its way to the puck loses some heat to it. So for that period **the water
reaching the coffee is cooler than the boiler reading says**, even when the boiler sits exactly on target.

The fork already sees the effect on the boiler: in the bench runs, a shot 12-18 minutes after switch-on dipped about
twice as far as one on a warm machine, with the heater flat out, even though the reading had held 93 °C for 90 seconds
beforehand ([write-up](boiler-control.md#the-dip-on-a-shot-graph-is-mostly-the-sensor)). About 30 minutes after switch-on it's fine.

GaggiMate's **temperature offset** doesn't help here. It's one fixed number, calibrated (by the flash-to-steam test)
once the machine is fully heat-soaked. It's right for a warm machine and too small during warm-up.

## What the fork already does

The controller firmware keeps a running estimate of the group head's temperature (`GroupHeadEstimate.h`). The group
head is modelled as one heat store, warmed by the boiler water and losing heat to the room. On the Silvia it's fitted to
logged warm-ups (`scripts/fit_warmup.py`): about 1343 J/°C of heat capacity and 4.3 W/°C of coupling to the water, a
time constant of about 5 minutes.

Today that estimate does one job: while the group head is soaking up heat, the heater adds that much power, so the
boiler doesn't sag 2-3.5 °C below target for 7-10 minutes after a cold start. It doesn't yet correct what comes out of
the group.

## The idea: lift the boiler while the group head is cold

Water passing through a cooler group head comes out somewhere between the boiler and group head temperatures:

```text
T_out ≈ T_boiler − α · (T_boiler − T_group)
```

**α** is the share of the boiler-to-group difference the water loses on the way through: 0 means it comes out at boiler
temperature, 1 means at group head temperature. To make `T_out` equal the target, the boiler has to sit higher by

```text
lift = α / (1 − α) · (T_boiler − T_group)
```

which is close to α times the difference when α is small. As the group head catches up, the difference shrinks and so
does the lift, until it reaches zero on a heat-soaked machine and the normal temperature offset takes over.

How it would work:

- **In the controller's heater**, which already has the group head estimate: it adds the lift to the temperature it
  controls to. The target you set stays as it is.
- **Brew mode only**, and only while the group head is more than about 0.5 °C behind the boiler. Never at steam
  temperatures.
- **Capped**, at about 4 °C, so a bad estimate can't push the boiler far from where you set it.
- **Shown on the display**: the controller reports the current lift, so the screen can say something like "warming
  group head +2.1 °C" next to the reading instead of an unexplained 95 °C. The telemetry logger records it.
- **Flush to target** (after steaming, change to Brew and double-tap Start) aims at the lifted temperature during
  warm-up, otherwise it would undo the lift.
- **One new setting, α**, with 0 meaning off. Machine profiles would carry a measured value.

## What's needed: one measurement

Nobody has measured α yet, and without it the lift is a guess. Measuring it needs a fast thermocouple probe (a Scace
device is better still) and a few cold starts:

1. Start from a machine that has been off for a few hours.
2. At about 5, 10, 15, 20 and 30 minutes after switching on, run a short flush, or a shot through a blind basket with the
   probe in the stream, and note the highest steady temperature of the water coming out.
3. Note the time and the boiler reading for each. On La Simona the telemetry logger records the boiler reading, and the
   group head estimate can be logged alongside it.
4. Repeat on two or three mornings. Single runs are noisy.

From those pairs of readings, α comes from fitting the formula above. If you'd like to contribute a set of readings from
your machine (model, voltage, insulation, probe), open an issue on this fork.

Without a probe, repeating the flash-to-steam test at a few times during warm-up gives a rough idea, but it's much
coarser.

## Limits and open questions

- **Water warms the group head too.** Every flush or shot heats the group head, and the estimate doesn't count that yet,
  so after a warm-up flush it thinks the group head is colder than it is and the lift comes out a little too big. The
  cap keeps that small. A planned change (one place in the firmware that tracks all the water through the boiler) lets
  the estimate count it properly.
- **One temperature for a whole group head.** The brass near the water path warms faster than the outside. α absorbs
  some of that, which is one reason to measure at several times rather than once.
- **The shot changes things as it runs.** The first part of a shot warms the group head, so the second half comes out
  hotter than the first. The lift aims at the start of the shot, which matters most for a cold machine.
- **Other machines.** The same idea applies to any single-boiler machine with a separate group head (Gaggia Classic,
  Silvia, and others), with its own α and group head values.

## Plan

1. Measure α on the Silvia.
2. Add the lift to La Simona: the controller's heater, the lift reported to the display and the logger, flush to target
   aiming at the lifted temperature, and the α setting.
3. Later, a fuller model of the boiler (element, water, group head and sensor, corrected by the thermocouple) gives a
   better group head temperature, with the water through the group counted, and the lift moves onto it.

---

_Last updated 3 December 2026._
