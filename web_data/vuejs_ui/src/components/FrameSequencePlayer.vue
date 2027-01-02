<script setup>
import { computed, nextTick, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { frameNumber, listFrameManifest, matchFrameSegments, PairedFrameBuffer } from '../frameSequence.js'

const props = defineProps({
    inputProject: { type: String, default: '' },
    outputProject: { type: String, default: '' },
    initialFrame: { type: String, default: '' },
    revision: { type: Number, default: 0 },
    inputKind: { type: String, default: 'input' },
    sourceProject: { type: String, default: '' },
    firstLabel: { type: String, default: 'Original' },
    secondLabel: { type: String, default: 'Generated' },
})

const DECODED_BUDGET = 192 * 1024 * 1024
const MAX_PAIRS = 16
const PRIME_PAIRS = 6
// A one-second test clip can stay fully decoded for seamless repeat.
const SHORT_CLIP_PAIRS = 24
const SHORT_CLIP_BUDGET = 384 * 1024 * 1024

const originalCanvas = ref(null)
const generatedCanvas = ref(null)
const segments = ref([])
const segmentIndex = ref(0)
const loadingManifest = ref(false)
const manifestError = ref('')
const playbackError = ref('')
const sceneNotice = ref('')
const playing = ref(false)
const buffering = ref(false)
const loop = ref(true)
const fps = ref(24)
const projectRate = ref(null)
const rateOptions = computed(() => [...new Set([12,15,23.976,24,25,29.97,30,48,50,60,120,
    ...(projectRate.value ? [projectRate.value.fps] : [])])].sort((a,b)=>a-b))
let rateController
let rateEpoch = 0
const speed = ref(1)
const current = ref(0)
const displayed = ref(-1)
const seekPreview = ref(null)
const loadedAhead = ref(0)
const bufferCapacity = ref(8)
const originalSize = ref('')
const generatedSize = ref('')

let manifestController
let manifestEpoch = 0
let raf = 0
let nextDeadline = null
let priming = true
let maxPairBytes = 0
let disposed = false
const records = computed(() => segments.value[segmentIndex.value] || [])
const count = computed(() => records.value.length)
const matchedCount = computed(() => segments.value.reduce((sum, segment) => sum + segment.length, 0))
const currentFrame = computed(() => records.value[displayed.value]?.name || records.value[current.value]?.name || '—')
const sliderIndex = computed(() => seekPreview.value ?? current.value)
const effectiveFps = computed(() => fps.value * speed.value)
const duration = computed(() => count.value / fps.value)

const buffer = new PairedFrameBuffer(onBufferChange)

function formatTime(seconds)
{
    const minutes = Math.floor(seconds / 60)
    const remainder = (seconds % 60).toFixed(2).padStart(5, '0')
    return String(minutes).padStart(2, '0') + ':' + remainder
}

function aheadIndices(index)
{
    const result = []

    for (let i = 0; i < Math.min(bufferCapacity.value, count.value); i++)
    {
        let pos = index + i

        if (pos >= count.value)
        {
            if (!loop.value)
            {
                break
            }

            pos %= count.value
        }

        result.push(pos)
    }

    return result
}

function updatePlan()
{
    if (!count.value || playbackError.value)
    {
        return
    }

    buffer.setPlan(aheadIndices(current.value), records.value)
    updateBufferedCount()
}

function updateBufferedCount()
{
    let ready = 0

    for (const index of aheadIndices(current.value))
    {
        if (!buffer.get(index))
        {
            break
        }

        ready++
    }

    loadedAhead.value = ready
}

function drawBitmap(canvas, bitmap)
{
    if (canvas.width !== bitmap.width || canvas.height !== bitmap.height)
    {
        canvas.width = bitmap.width
        canvas.height = bitmap.height
    }

    canvas.getContext('2d', { alpha: false }).drawImage(bitmap, 0, 0)
}

function drawFrame(index)
{
    const pair = buffer.get(index)

    if (!pair || !originalCanvas.value || !generatedCanvas.value)
    {
        return false
    }

    // Both images are fully decoded before either canvas is updated.
    // Drawing both in the same task ensures they remain in sync.
    drawBitmap(originalCanvas.value, pair.original)
    drawBitmap(generatedCanvas.value, pair.generated)
    originalSize.value = pair.original.width + ' × ' + pair.original.height
    generatedSize.value = pair.generated.width + ' × ' + pair.generated.height
    displayed.value = index

    const bytes = 4 * (pair.original.width * pair.original.height +
        pair.generated.width * pair.generated.height)
    maxPairBytes = Math.max(maxPairBytes, bytes)
    const shortClip = count.value <= SHORT_CLIP_PAIRS
    const budget = shortClip ? SHORT_CLIP_BUDGET : DECODED_BUDGET
    const limit = shortClip ? SHORT_CLIP_PAIRS : MAX_PAIRS
    bufferCapacity.value = Math.max(2, Math.min(limit, Math.floor(budget / maxPairBytes)))

    return true
}

function clearPlayback()
{
    pause()
    buffer.reset()
    displayed.value = -1
    current.value = 0
    seekPreview.value = null
    loadedAhead.value = 0
    originalSize.value = ''
    generatedSize.value = ''
    buffering.value = false
    playbackError.value = ''
    maxPairBytes = 0
    bufferCapacity.value = 8
}

function pause()
{
    playing.value = false
    cancelAnimationFrame(raf)
    raf = 0
    nextDeadline = null
    priming = true
    buffering.value = count.value > 0 && displayed.value !== current.value && !playbackError.value
}

function failPlayback(index)
{
    playbackError.value = buffer.error(index) || 'Could not display frame pair.'
    pause()
    buffering.value = false
    // Abort future loads on failure; require an explicit retry.
    buffer.setPlan([], [])
    loadedAhead.value = 0
}

function onBufferChange()
{
    if (disposed || !count.value || playbackError.value)
    {
        return
    }

    updateBufferedCount()

    if (buffer.error(current.value))
    {
        failPlayback(current.value)
        return
    }

    if (displayed.value !== current.value && drawFrame(current.value))
    {
        // Decoded dimensions may change the permitted cache size.
        updatePlan()
    }

    if (!playing.value)
    {
        buffering.value = displayed.value !== current.value
    }
}

function seek(index)
{
    if (!count.value)
    {
        return
    }

    pause()
    playbackError.value = ''
    sceneNotice.value = ''
    seekPreview.value = null
    current.value = Math.max(0, Math.min(count.value - 1, index))
    updatePlan()

    if (buffer.error(current.value))
    {
        buffer.reset()
        updatePlan()
    }

    if (displayed.value !== current.value)
    {
        drawFrame(current.value)
        updatePlan()
    }

    buffering.value = displayed.value !== current.value
}

function tick(now)
{
    raf = 0

    if (!playing.value)
    {
        return
    }

    const ahead = aheadIndices(current.value)
    const fitsEntireClip = count.value <= SHORT_CLIP_PAIRS && bufferCapacity.value >= count.value
    const required = fitsEntireClip ? ahead.length : Math.min(PRIME_PAIRS, ahead.length)

    if (priming)
    {
        const requiredIndices = ahead.slice(0, required)
        const failedIndex = requiredIndices.find(index => buffer.error(index))

        if (failedIndex !== undefined)
        {
            failPlayback(failedIndex)
            return
        }

        updateBufferedCount()

        if (loadedAhead.value < required || displayed.value !== current.value)
        {
            buffering.value = true
        }
        else
        {
            priming = false
            buffering.value = false
            nextDeadline = now + 1000 / effectiveFps.value
        }

        raf = requestAnimationFrame(tick)
        return
    }

    if (now >= nextDeadline)
    {
        let next = current.value + 1

        if (next >= count.value)
        {
            if (!loop.value)
            {
                pause()
                return
            }

            next = 0
        }

        if (buffer.error(next))
        {
            failPlayback(next)
            return
        }

        current.value = next

        if (!drawFrame(next))
        {
            // Keep the last synchronized pair on screen until both next
            // images arrive. Never skip ahead to catch up with wall clock.
            priming = true
            buffering.value = true
            nextDeadline = null
        }
        else
        {
            const interval = 1000 / effectiveFps.value
            nextDeadline += interval

            // Avoid a fast burst after a long browser scheduling stall.
            if (now >= nextDeadline)
            {
                nextDeadline = now + interval
            }
        }

        updatePlan()
    }

    raf = requestAnimationFrame(tick)
}

function play()
{
    if (count.value <= 1 || playing.value)
    {
        return
    }

    if (playbackError.value)
    {
        playbackError.value = ''
        buffer.reset()
    }

    if (!loop.value && current.value === count.value - 1)
    {
        seek(0)
    }

    sceneNotice.value = ''
    seekPreview.value = null
    priming = true
    playing.value = true
    buffering.value = true
    updatePlan()
    onBufferChange()

    if (playing.value)
    {
        raf = requestAnimationFrame(tick)
    }
}

function togglePlay()
{
    if (playing.value)
    {
        pause()
    }
    else
    {
        play()
    }
}

function selectSegment(index, position = 0)
{
    if (!segments.value[index])
    {
        return
    }

    clearPlayback()
    segmentIndex.value = index
    seek(position)
}

// Scene selection uses actual matching filename numbers, not assumed offsets.
function seekScene(start, end)
{
    for (let i = 0; i < segments.value.length; i++)
    {
        const index = segments.value[i].findIndex(frame => frame.number >= start && frame.number <= end)

        if (index !== -1)
        {
            if (segmentIndex.value !== i)
            {
                selectSegment(i, index)
            }
            else
            {
                seek(index)
            }

            return
        }
    }

    pause()
    sceneNotice.value = 'No matched original/generated frames in this scene.'
}

defineExpose({ seekScene })

async function loadManifests()
{
    const epoch = ++manifestEpoch
    manifestController?.abort()
    clearPlayback()
    segments.value = []
    segmentIndex.value = 0
    manifestError.value = ''
    sceneNotice.value = ''
    loadingManifest.value = false

    if (!props.inputProject || !props.outputProject)
    {
        return
    }

    const controller = new AbortController()
    manifestController = controller
    loadingManifest.value = true

    try
    {
        const [original, generated] = await Promise.all([
            listFrameManifest(props.inputKind, props.inputProject, controller.signal),
            listFrameManifest('output', props.outputProject, controller.signal),
        ])

        if (epoch !== manifestEpoch || disposed)
        {
            return
        }

        segments.value = matchFrameSegments(original, generated)
        await nextTick()

        if (epoch !== manifestEpoch || disposed || !segments.value.length)
        {
            return
        }

        const initial = frameNumber(props.initialFrame)
        const index = segments.value.findIndex(segment =>
            initial !== null && initial >= segment[0].number && initial <= segment.at(-1).number)

        selectSegment(index < 0 ? 0 : index,
            index < 0 ? 0 : initial - segments.value[index][0].number)
    }
    catch (err)
    {
        if (epoch === manifestEpoch && !disposed)
        {
            manifestError.value = err.message
            controller.abort()
        }
    }
    finally
    {
        if (epoch === manifestEpoch && !disposed)
        {
            loadingManifest.value = false
        }
    }
}

function onScrub(event)
{
    pause()
    seekPreview.value = Number(event.target.value)
}

function commitScrub(event)
{
    seek(Number(event.target.value))
}

function onVisibilityChange()
{
    if (document.hidden && playing.value)
    {
        pause()
    }
}

watch(() => props.sourceProject || (props.inputKind === 'input' ? props.inputProject : ''), async project =>
{
    rateController?.abort()
    const epoch = ++rateEpoch
    projectRate.value = null
    fps.value = 24
    if (!project) return
    const controller = new AbortController()
    rateController = controller
    try
    {
        const rate = await api.frameRate(project, controller.signal)
        if (epoch !== rateEpoch || disposed) return
        if (Number.isFinite(rate.fps) && rate.fps > 0)
        {
            projectRate.value = rate
            if (fps.value === 24) fps.value = rate.fps
        }
    }
    catch (error)
    {
        // Legacy projects and servers have no extraction sidecar; retain
        // manual playback FPS controls and the existing 24 FPS fallback.
    }
}, { immediate: true })
watch([() => props.inputProject, () => props.outputProject, () => props.inputKind, () => props.revision], loadManifests, { immediate: true })
watch(loop, updatePlan)
watch([fps, speed], () =>
{
    if (playing.value && !priming)
    {
        nextDeadline = performance.now() + 1000 / effectiveFps.value
    }
})

document.addEventListener('visibilitychange', onVisibilityChange)
onUnmounted(() =>
{
    disposed = true
    manifestEpoch++
    ++rateEpoch
    rateController?.abort()
    manifestController?.abort()
    pause()
    buffer.reset()
    document.removeEventListener('visibilitychange', onVisibilityChange)
})
</script>

<template>
    <div class="sequence-player">
        <div v-if="loadingManifest" class="empty-state compact" role="status">Loading matching frame names…</div>
        <div v-else-if="manifestError" class="error-box" role="alert">{{ manifestError }}</div>
        <div v-else-if="!count" class="empty-state compact">
            <strong>No matching frames</strong>
            <span>Select original and generated folders containing the same frame names, then refresh.</span>
        </div>

        <div v-show="count > 0 && !loadingManifest" class="sequence-content">
            <div class="player-range">
                <label>Continuous range
                    <select :value="segmentIndex" @change="selectSegment(Number($event.target.value))">
                        <option v-for="(segment, i) in segments" :key="segment[0].name" :value="i">
                            {{ segment[0].number }}–{{ segment.at(-1).number }} ({{ segment.length }} frames)
                        </option>
                    </select>
                </label>
                <div class="player-range-meta">
                    <strong>{{ matchedCount.toLocaleString() }} matched frames</strong>
                    <span class="small muted">{{ segments.length }} continuous {{ segments.length === 1 ? 'range' : 'ranges' }} · no skipped gaps</span>
                </div>
            </div>
            <div class="comparison-title"><span>Synced playback</span><code data-testid="playback-frame">{{ currentFrame }}</code></div>
            <div class="comparison">
                <figure>
                    <figcaption class="player-caption">{{ firstLabel }} <span>{{ originalSize }}</span></figcaption>
                    <div class="preview player-preview">
                        <canvas ref="originalCanvas" v-show="displayed >= 0" :aria-label="firstLabel + ' playback'"></canvas>
                        <span v-if="displayed < 0" class="player-placeholder">Loading {{ firstLabel.toLowerCase() }}…</span>
                    </div>
                </figure>
                <figure>
                    <figcaption class="player-caption">{{ secondLabel }} <span>{{ generatedSize }}</span></figcaption>
                    <div class="preview player-preview">
                        <canvas ref="generatedCanvas" v-show="displayed >= 0" :aria-label="secondLabel + ' playback'"></canvas>
                        <span v-if="displayed < 0" class="player-placeholder">Loading {{ secondLabel.toLowerCase() }}…</span>
                    </div>
                </figure>
            </div>

            <div class="player-controls">
                <div class="player-timeline">
                    <input type="range" class="timeline" aria-label="Playback position" min="0"
                        :max="Math.max(0, count - 1)" :value="sliderIndex" :disabled="count <= 1"
                        @input="onScrub" @change="commitScrub" @pointercancel="seekPreview = null" />
                    <div class="player-time">
                        <span>{{ formatTime(sliderIndex / fps) }} / {{ formatTime(duration) }}</span>
                        <span>Frame {{ sliderIndex + 1 }} / {{ count }}</span>
                    </div>
                </div>
                <div class="player-transport">
                    <div class="transport-buttons">
                        <button class="sequence-step secondary small-button" aria-label="Previous frame" :disabled="current <= 0" @click="seek(current - 1)">|◀</button>
                        <button class="primary player-play" :disabled="count <= 1" @click="togglePlay">{{ playing ? 'Pause' : 'Play' }}</button>
                        <button class="sequence-step secondary small-button" aria-label="Next frame" :disabled="current >= count - 1" @click="seek(current + 1)">▶|</button>
                    </div>
                    <div class="transport-options">
                        <label>Source FPS
                            <select v-model.number="fps" aria-label="Source FPS">
                                <option v-for="value in rateOptions" :key="value" :value="value">{{ Number(value.toFixed(6)) }}{{ value === projectRate?.fps ? ' (extracted)' : '' }}</option>
                            </select>
                        </label>
                        <label>Speed
                            <select v-model.number="speed" aria-label="Playback speed">
                                <option v-for="value in [0.25, 0.5, 1, 1.5, 2]" :key="value" :value="value">{{ value }}×</option>
                            </select>
                        </label>
                        <label class="loop-toggle"><input v-model="loop" type="checkbox" /> Loop</label>
                    </div>
                </div>
                <div class="buffer-status" role="status">
                    <span><span class="dot" :class="{ online: playing && !buffering }"></span> {{ playbackError ? 'Stopped' : buffering ? 'Buffering…' : playing ? 'Playing' : 'Paused' }}</span>
                    <span>{{ loadedAhead }} / {{ aheadIndices(current).length }} pairs buffered · {{ effectiveFps.toFixed(2).replace(/\.00$/, '') }} FPS target</span>
                </div>
                <p v-if="playbackError" class="error-box" role="alert">{{ playbackError }} <button class="text-button" @click="seek(current)">Retry frame</button></p>
                <p v-if="sceneNotice" class="field-note warning" role="status">{{ sceneNotice }}</p>
            </div>
        </div>
    </div>
</template>
