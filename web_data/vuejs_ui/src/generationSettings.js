import { computed, onUnmounted, reactive, ref, watch } from 'vue'
import { api } from './api.js'
import { DEFAULT_SAMPLING_STEPS, validSamplingSteps } from './workflow.js'

const KEY = 'image-engine.common-generation.v1'
const int = (value, low, high) => Number.isSafeInteger(value) && value >= low && value <= high
const validEdge = value => int(value, 128, 2048) && value % 32 === 0

function readPreferences()
{
    try { return JSON.parse(localStorage.getItem(KEY) || '{}') || {} }
    catch { return {} }
}

const saved = readPreferences()
export const generationSettings = reactive({
    longEdge: validEdge(saved.longEdge) ? saved.longEdge : 1024,
    samplingSteps: validSamplingSteps(saved.samplingSteps) ? saved.samplingSteps : DEFAULT_SAMPLING_STEPS,
    cooldownFrames: int(saved.cooldownFrames, 0, 1000000) ? saved.cooldownFrames : 0,
    cooldownMinutes: int(saved.cooldownMinutes, 1, 1440) ? saved.cooldownMinutes : 5,
})

export const validCooldown = () => int(generationSettings.cooldownFrames, 0, 1000000) &&
    (generationSettings.cooldownFrames === 0 || int(generationSettings.cooldownMinutes, 1, 1440))

export function validGeneration({ edge = true, flux = true } = {})
{
    return (!edge || validEdge(generationSettings.longEdge)) &&
        (!flux || validSamplingSteps(generationSettings.samplingSteps)) && validCooldown()
}

export function generationPayload({ edge = true, flux = true } = {})
{
    return {
        ...(edge ? { long_edge: generationSettings.longEdge } : {}),
        sampling_steps: flux ? generationSettings.samplingSteps : DEFAULT_SAMPLING_STEPS,
        cooldown_every_frames: generationSettings.cooldownFrames,
        cooldown_seconds: generationSettings.cooldownFrames ? generationSettings.cooldownMinutes * 60 : 0,
    }
}

// Preferences are global across all generating panels. Ranges belong to the
// selected source and feature (a one-frame test should not limit later repairs).
watch(generationSettings, () =>
{
    if (!validGeneration()) return
    try { localStorage.setItem(KEY, JSON.stringify(generationSettings)) }
    catch { /* Private browsing may disable storage. In-memory settings still work. */ }
}, { deep: true })

export function rangeValid(first, last, total, limit = 50000)
{
    return total > 0 && int(first, 0, total - 1) &&
        int(last, first, total - 1) && last - first + 1 <= limit
}

export function useFrameRange(project, defaultFrames = 24, limit = 50000)
{
    const first = ref(0)
    const last = ref(0)
    const frameCount = ref(null)
    const pending = ref(false)
    const error = ref('')
    let controller
    let token = 0
    watch(project, async name =>
    {
        controller?.abort()
        const current = ++token
        frameCount.value = null
        first.value = 0
        last.value = 0
        pending.value = Boolean(name)
        error.value = ''
        if (!name) return
        controller = new AbortController()
        try
        {
            const info = await api.frames('input', name, 0, 1, controller.signal)
            if (current !== token) return
            if (!Number.isSafeInteger(info.total) || info.total < 0) throw new Error('Invalid source frame count.')
            frameCount.value = info.total
            last.value = Math.max(0, Math.min(info.total, defaultFrames || limit, limit) - 1)
        }
        catch (err)
        {
            if (current === token && err.name !== 'AbortError') error.value = err.message
        }
        finally
        {
            if (current === token) pending.value = false
        }
    }, { immediate: true })
    onUnmounted(() => { ++token; controller?.abort() })
    const valid = computed(() => !pending.value && rangeValid(first.value, last.value, frameCount.value, limit))
    const payload = () => ({ first_frame: first.value, last_frame: last.value })
    const contains = index => Number.isInteger(index) && index >= first.value && index <= last.value
    return { first, last, frameCount, pending, error, valid, payload, contains }
}
