import { api } from './api.js'

const PAGE_SIZE = 200
const FRAME_PATTERN = /^frame_(\d{8})\.png$/
const MAX_ACTIVE_PAIRS = 3
const PAIR_TIMEOUT_MS = 20000

export function frameNumber(name)
{
    const match = FRAME_PATTERN.exec(name)
    return match ? Number(match[1]) : null
}

// Read names only, not image payloads. The C++ endpoint caps pages at 200.
export async function listFrameManifest(kind, project, signal)
{
    const items = []
    let total = null

    for (let offset = 0; total === null || offset < total;)
    {
        const page = await api.frames(kind, project, offset, PAGE_SIZE, signal)

        if (total === null)
        {
            total = page.total
        }

        if (!Number.isSafeInteger(total) || total < 0 || !Array.isArray(page.items))
        {
            throw new Error('Invalid frame manifest returned by the server.')
        }

        const count = Math.min(page.items.length, total - offset)

        if (count < 1 && offset < total)
        {
            throw new Error('Frame folder changed during loading. Refresh and try again.')
        }

        items.push(...page.items.slice(0, count))
        offset += count

        if (total === 0)
        {
            break
        }
    }

    if (new Set(items.map(item => item.name)).size !== items.length)
    {
        throw new Error('Frame folder changed during loading. Refresh and try again.')
    }

    return items
}

// Playback only matching frame names, and never silently jump across gaps.
export function matchFrameSegments(original, generated)
{
    const source = new Map(original.map(frame => [frame.name, frame]))
    const matched = generated
        .filter(frame => source.has(frame.name) && frameNumber(frame.name) !== null)
        .map(frame => ({
            name: frame.name,
            number: frameNumber(frame.name),
            original: source.get(frame.name).url,
            generated: frame.url,
        }))
        .sort((a, b) => a.number - b.number)

    const segments = []

    for (const frame of matched)
    {
        const last = segments.at(-1)

        if (!last || last.at(-1).number + 1 !== frame.number)
        {
            segments.push([frame])
        }
        else
        {
            last.push(frame)
        }
    }

    return segments
}

async function decodeImage(url, signal)
{
    const response = await fetch(url, { signal, cache: 'no-store' })

    if (!response.ok)
    {
        throw new Error('HTTP ' + response.status + ' while loading frame.')
    }

    return createImageBitmap(await response.blob())
}

// Cache decoded image pairs, not DOM images. Every removed bitmap is closed.
// Limit active pairs to three (six simultaneous image fetches at most).
export class PairedFrameBuffer
{
    constructor(onChange)
    {
        this.onChange = onChange
        this.cache = new Map()
        this.failed = new Map()
        this.tasks = new Set()
        this.plan = []
        this.records = []
        this.generation = 0
    }

    get(index)
    {
        return this.cache.get(index)
    }

    error(index)
    {
        return this.failed.get(index)
    }

    reset()
    {
        this.generation++
        this.plan = []
        this.records = []

        for (const pair of this.cache.values())
        {
            pair.original.close()
            pair.generated.close()
        }

        this.cache.clear()
        this.failed.clear()

        for (const task of this.tasks)
        {
            task.controller.abort()
        }
    }

    setPlan(indices, records)
    {
        this.plan = indices
        this.records = records
        const wanted = new Set(indices)

        for (const [index, pair] of this.cache)
        {
            if (!wanted.has(index))
            {
                pair.original.close()
                pair.generated.close()
                this.cache.delete(index)
            }
        }

        for (const index of this.failed.keys())
        {
            if (!wanted.has(index))
            {
                this.failed.delete(index)
            }
        }

        for (const task of this.tasks)
        {
            if (task.generation !== this.generation || !wanted.has(task.index))
            {
                task.controller.abort()
            }
        }

        this.pump()
    }

    pump()
    {
        while (this.tasks.size < MAX_ACTIVE_PAIRS)
        {
            const index = this.plan.find(i => !this.cache.has(i) && !this.failed.has(i) &&
                ![...this.tasks].some(task => task.index === i && task.generation === this.generation))

            if (index === undefined)
            {
                break
            }

            this.load(index)
        }
    }

    async load(index)
    {
        const frame = this.records[index]
        const controller = new AbortController()
        const task = { index, generation: this.generation, controller }
        this.tasks.add(task)
        let timedOut = false

        const timeout = setTimeout(() =>
        {
            timedOut = true
            controller.abort()
        }, PAIR_TIMEOUT_MS)

        try
        {
            const results = await Promise.allSettled([
                decodeImage(frame.original, controller.signal),
                decodeImage(frame.generated, controller.signal),
            ])
            const wanted = task.generation === this.generation && this.plan.includes(index)

            if (wanted && !controller.signal.aborted && results.every(result => result.status === 'fulfilled'))
            {
                this.cache.set(index, { original: results[0].value, generated: results[1].value })
            }
            else
            {
                for (const result of results)
                {
                    if (result.status === 'fulfilled')
                    {
                        result.value.close()
                    }
                }

                if (wanted && (timedOut || !controller.signal.aborted))
                {
                    const failure = results.find(result => result.status === 'rejected')
                    this.failed.set(index, frame.name + ': ' +
                        (timedOut ? 'Frame loading timed out.' : (failure?.reason?.message || 'Image decoding failed.')))
                }
            }
        }
        finally
        {
            clearTimeout(timeout)
            this.tasks.delete(task)

            if (task.generation === this.generation && this.plan.includes(index))
            {
                this.onChange()
            }

            this.pump()
        }
    }
}
