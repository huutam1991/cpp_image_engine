import assert from 'node:assert/strict'
import { cooldownReading, synchronizeCooldown } from './cooldownClock.js'

// Opening the dashboard halfway through a five-minute break still shows 50%.
const job = { id: 7, state: 'running', cooldown_deadline_ms: 900000,
    cooldown_remaining_ms: 150000, cooldown_duration_seconds: 300 }
let clock = synchronizeCooldown(job, null, 1000)
assert.deepEqual(cooldownReading(clock, 1000), { seconds: 150, time: '02:30', fraction: 0.5 })
assert.equal(cooldownReading(clock, 2000).time, '02:29')
// An overlapping API poll with transport delay cannot increase the countdown.
clock = synchronizeCooldown({ ...job, cooldown_remaining_ms: 149000 }, clock, 2200)
assert.equal(clock.deadline, 151000)
assert.equal(cooldownReading(clock, 2200).time, '02:29')
assert.equal(cooldownReading(clock, 151000).time, '00:00')
assert.equal(cooldownReading(clock, 152000).fraction, 0)
// A server-confirmed new break of the same job resets its full ring and clock.
clock = synchronizeCooldown({ ...job, cooldown_deadline_ms: 1300000, cooldown_remaining_ms: 300000 }, clock, 201000)
assert.deepEqual(cooldownReading(clock, 201000), { seconds: 300, time: '05:00', fraction: 1 })
assert.equal(synchronizeCooldown({ ...job, state: 'cancelled' }, clock, 201000), null)
assert.equal(synchronizeCooldown({ ...job, cooldown_deadline_ms: 0, cooldown_remaining_ms: 0 }, clock, 201000), null)
const oldServer = synchronizeCooldown({ id: 8, state: 'running', cooldown_remaining_seconds: 60 }, null, 0)
assert.equal(cooldownReading(oldServer, 0).fraction, null)
assert.equal(cooldownReading(oldServer, 1000).time, '00:59')
assert.equal(cooldownReading({ deadline: 3661000, durationMs: 7200000 }, 0).time, '01:01:01')
console.log('PASS: accurate partial-break ring, monotonic seconds, repeat breaks, resume/cancel, legacy API and hours')
