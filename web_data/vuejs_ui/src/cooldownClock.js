// Interpolate server-reported remaining time against the client's monotonic
// clock. A unique server deadline identifies each cooldown, even in one job.
// Repeated polling must not restart the countdown or make it jump backwards.
export function synchronizeCooldown(job, previous, now)
{
    if (job?.state !== 'running') return null
    const marker = Number.isFinite(job.cooldown_deadline_ms) ? job.cooldown_deadline_ms : null
    const remainingMs = Math.max(0, Number.isFinite(job.cooldown_remaining_ms)
        ? job.cooldown_remaining_ms : (job.cooldown_remaining_seconds || 0) * 1000)
    if (marker === 0 || (marker === null && remainingMs === 0)) return null
    const proposedDeadline = now + remainingMs
    const sameBreak = previous && previous.id === job.id && previous.marker === marker &&
        (marker !== null || proposedDeadline <= previous.deadline + 1500)
    const durationMs = Number.isFinite(job.cooldown_duration_seconds) && job.cooldown_duration_seconds > 0
        ? job.cooldown_duration_seconds * 1000 : 0
    return {
        id: job.id,
        marker,
        deadline: sameBreak ? Math.min(previous.deadline, proposedDeadline) : proposedDeadline,
        durationMs,
    }
}

export function cooldownReading(clock, now)
{
    const remainingMs = clock ? Math.max(0, clock.deadline - now) : 0
    const seconds = Math.ceil(remainingMs / 1000)
    const hours = Math.floor(seconds / 3600)
    const minutes = Math.floor(seconds % 3600 / 60)
    const pad = value => String(value).padStart(2, '0')
    return {
        seconds,
        time: (hours ? pad(hours) + ':' : '') + pad(minutes) + ':' + pad(seconds % 60),
        fraction: clock?.durationMs ? Math.min(1, remainingMs / clock.durationMs) : null,
    }
}
