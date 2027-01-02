<script setup>
import { computed, onUnmounted, reactive, ref, watch } from 'vue'
import { api } from '../api.js'
import VideoRangeSelector from './VideoRangeSelector.vue'
import { stages, DEFAULT_SAMPLING_STEPS, MAX_SAMPLING_STEPS, validSamplingSteps } from '../workflow.js'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean,
    submitting: Boolean,
})
const emit = defineEmits(['submit'])
const stage = ref('download')
const form = reactive({
    url: '',
    video: '',
    extractProject: '',
    fps: '',
    project: '',
    threshold: 0.15,
    output: '',
    customOutput: '',
    first_frame: 0,
    last_frame: 23,
    long_edge: 1024,
    sampling_steps: DEFAULT_SAMPLING_STEPS,
    prompt: '',
})

const extractionSelection = ref({ mode: 'all', ranges: [], start_ms: null })
const sourceRate = ref(null)
const sourcePending = ref(false)
const sourceError = ref('')
const useSource = ref(true)
let probeController
let probeEpoch = 0
const sourceFpsText = computed(() => Number.isFinite(sourceRate.value?.fps)
    ? Number(sourceRate.value.fps.toFixed(6)).toString() : '')
const current = computed(() => stages.find((s) => s.key === stage.value))

watch(() => props.workspace.videos, (videos) =>
{
    if (!videos.includes(form.video))
    {
        form.video = videos[0] || ''
    }
}, { immediate: true })

watch(() => props.workspace.input_projects, (projects) =>
{
    if (!projects.includes(form.project))
    {
        form.project = projects[0] || ''
    }
}, { immediate: true })

watch(() => form.video, (video, old) =>
{
    extractionSelection.value = { mode: 'all', ranges: [], start_ms: null }
    const stem = (v) => v.replace(/\.[^.]+$/, '')
    if (!form.extractProject || form.extractProject === stem(old || ''))
    {
        form.extractProject = stem(video)
    }
    probeController?.abort()
    const epoch = ++probeEpoch
    sourceRate.value = null
    sourceError.value = ''
    useSource.value = true
    form.fps = ''
    sourcePending.value = Boolean(video)
    if (!video) return
    const controller = new AbortController()
    probeController = controller
    api.videoInfo(video, controller.signal).then(info =>
    {
        if (epoch !== probeEpoch) return
        if (Number.isFinite(info.fps) && info.fps > 0)
        {
            sourceRate.value = info
            if (useSource.value) form.fps = Number(info.fps.toFixed(6))
        }
        else
        {
            sourceError.value = 'FPS metadata unavailable. Source mode still preserves every decoded frame.'
        }
    }).catch(err =>
    {
        if (epoch !== probeEpoch || err.name === 'AbortError') return
        sourceError.value = 'Could not detect FPS. Source mode still preserves every decoded frame.'
    }).finally(() =>
    {
        if (epoch === probeEpoch) sourcePending.value = false
    })
}, { immediate: true })

function resetFps()
{
    useSource.value = true
    form.fps = sourceRate.value ? Number(sourceRate.value.fps.toFixed(6)) : ''
}
const NEW_FOLDER = '$new'
const outputFolders = computed(() => [...new Set([
    form.project, ...props.workspace.output_projects,
].filter(Boolean))])
const outputFolder = computed(() => form.output === NEW_FOLDER ? form.customOutput : form.output)
const frameCount = ref(null)
const frameCountPending = ref(false)
const frameCountError = ref('')
let rangeController
let rangeEpoch = 0
let rangeProject = ''

onUnmounted(() =>
{
    ++probeEpoch
    probeController?.abort()
    ++rangeEpoch
    rangeController?.abort()
})

watch(() => form.project, (project) =>
{
    form.output = project
    form.customOutput = ''
    form.first_frame = 0
    form.last_frame = 23
    rangeProject = ''
    frameCount.value = null
}, { immediate: true })

watch([stage, () => form.project], async ([step, project]) =>
{
    rangeController?.abort()
    const epoch = ++rangeEpoch
    frameCountPending.value = false
    frameCountError.value = ''
    if (step !== 'batch' || !project) return

    frameCountPending.value = true
    const controller = new AbortController()
    rangeController = controller
    try
    {
        const info = await api.frames('input', project, 0, 1, controller.signal)
        if (epoch !== rangeEpoch) return
        if (!Number.isSafeInteger(info.total) || info.total < 0)
        {
            throw new Error('Invalid source frame count.')
        }
        frameCount.value = info.total
        if (rangeProject !== project)
        {
            form.first_frame = 0
            form.last_frame = Math.max(0, Math.min(23, info.total - 1))
            rangeProject = project
        }
    }
    catch (err)
    {
        if (epoch === rangeEpoch && err.name !== 'AbortError')
        {
            frameCount.value = null
            frameCountError.value = err.message || 'Could not load source frame count.'
        }
    }
    finally
    {
        if (epoch === rangeEpoch) frameCountPending.value = false
    }
}, { immediate: true })

function selectAllFrames()
{
    if (frameCount.value > 0)
    {
        form.first_frame = 0
        form.last_frame = frameCount.value - 1
    }
}

const validName = (value) => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(value)
const validInt = (value, low, high) => Number.isInteger(value) && value >= low && value <= high

const validation = computed(() =>
{
    if (stage.value === 'download')
    {
        return /^https:\/\/(?:(?:www\.|m\.)?youtube\.com\/watch\?|(?:www\.)?youtube\.com\/shorts\/|youtu\.be\/).+/.test(form.url.trim())
            ? '' : 'Enter a valid HTTPS YouTube video URL.'
    }

    if (stage.value === 'extract')
    {
        if (!props.workspace.videos.includes(form.video)) return 'Select an input video.'
        if (!validName(form.extractProject)) return 'Use a folder name with letters, numbers, underscores, hyphens or periods.'
        if (!useSource.value && (!Number.isFinite(form.fps) || form.fps < 0.01 || form.fps > 240)) return 'Custom FPS must be between 0.01 and 240.'
        if (extractionSelection.value.mode === 'segments')
        {
            if (extractionSelection.value.start_ms !== null) return 'Mark the end of the current segment or cancel its start.'
            if (!extractionSelection.value.ranges.length) return 'Select at least one segment or choose Entire video.'
        }
        return ''
    }

    if (!props.workspace.input_projects.includes(form.project)) return 'Select a frame project.'

    if (stage.value === 'scene')
    {
        return typeof form.threshold === 'number' && form.threshold > 0 && form.threshold <= 1
            ? '' : 'Threshold must be greater than 0 and at most 1.'
    }

    if (!validName(outputFolder.value)) return 'Enter a valid output folder.'
    if (frameCountPending.value) return 'Loading source frame count…'
    if (frameCountError.value) return frameCountError.value
    if (!frameCount.value) return 'No source frames available.'
    const last = Math.min(frameCount.value - 1, 99999999)
    if (!validInt(form.first_frame, 0, last) || !validInt(form.last_frame, form.first_frame, last))
        return 'Choose a valid inclusive frame range (0–' + last + ').'
    if (!validInt(form.long_edge, 128, 2048) || form.long_edge % 32 !== 0) return 'Long edge must be a multiple of 32 between 128 and 2048.'
    if (!validSamplingSteps(form.sampling_steps)) return 'Sampling steps must be an integer from 1 to 100.'
    if (new TextEncoder().encode(form.prompt).length > 16000) return 'Prompt is too long (16,000 UTF-8 bytes maximum).'
    return ''
})

function submit()
{
    if (validation.value || props.submitting || !props.connected)
    {
        return
    }

    const body = { stage: stage.value }

    if (stage.value === 'download')
    {
        Object.assign(body, { url: form.url.trim() })
    }
    else if (stage.value === 'extract')
    {
        Object.assign(body, { video: form.video, project: form.extractProject, fps: useSource.value ? 0 : form.fps })
        if (extractionSelection.value.mode === 'segments')
        {
            body.ranges = extractionSelection.value.ranges
        }
    }
    else if (stage.value === 'scene')
    {
        Object.assign(body, { project: form.project, threshold: form.threshold })
    }
    else
    {
        Object.assign(body, {
            project: form.project,
            output: outputFolder.value,
            first_frame: form.first_frame,
            last_frame: form.last_frame,
            long_edge: form.long_edge,
            sampling_steps: form.sampling_steps,
            prompt: form.prompt,
        })
    }

    emit('submit', body)
}
</script>

<template>
    <section class="panel workflow-panel">
        <div class="panel-heading">
            <div><h2>Pipeline</h2><p>Choose a processing step.</p></div>
            <span class="small muted">4 available</span>
        </div>

        <div class="stage-tabs" role="tablist" aria-label="Pipeline stages">
            <button v-for="(item, i) in stages" :key="item.key" type="button" role="tab"
                :aria-selected="stage === item.key" :class="{ selected: stage === item.key }"
                @click="stage = item.key">
                <span class="stage-number">{{ i + 1 }}</span>
                <span>{{ item.name }}</span>
            </button>
        </div>

        <form class="stage-form" @submit.prevent="submit">
            <div class="form-heading">
                <div><h3>{{ current.name }}</h3><p>{{ current.description }}</p></div>
                <code class="module-name">{{ current.module }}</code>
            </div>

            <template v-if="stage === 'download'">
                <label>YouTube URL
                    <input v-model="form.url" type="url" required maxlength="4096" placeholder="https://www.youtube.com/watch?v=…" />
                </label>
                <p class="field-note">Video only · original stream · no transcoding. Use videos you have permission to process.</p>
            </template>

            <template v-else-if="stage === 'extract'">
                <label>Input video
                    <select v-model="form.video" required>
                        <option disabled value="">No video available</option>
                        <option v-for="video in workspace.videos" :key="video" :value="video">{{ video }}</option>
                    </select>
                </label>
                <VideoRangeSelector v-if="form.video" :key="form.video" :video="form.video" v-model="extractionSelection" />
                <div class="form-row">
                    <label>Frame folder <input v-model.trim="form.extractProject" required placeholder="video_1" /></label>
                    <label>FPS
                        <input v-model.number="form.fps" :required="!useSource" type="number"
                            :min="useSource ? undefined : 0.01" :max="useSource ? undefined : 240" step="any"
                            placeholder="Source rate" @input="useSource = false" />
                    </label>
                </div>
                <div class="fps-note">
                    <span v-if="sourcePending" class="field-note" role="status">Detecting source FPS…</span>
                    <span v-else-if="sourceRate" class="field-note">Source {{ sourceRate.kind === 'nominal' ? 'nominal' : 'average' }} FPS: <strong>{{ sourceFpsText }}</strong> ({{ sourceRate.rate }})</span>
                    <span v-else-if="sourceError" class="field-note warning">{{ sourceError }}</span>
                    <button type="button" class="text-button" @click="resetFps">Use source FPS</button>
                </div>
                <p class="field-note">Output: input_image/{{ form.extractProject || '…' }} · {{ extractionSelection.mode === 'segments' ? 'Selected segments · ' : '' }}{{ useSource ? (extractionSelection.mode === 'segments' ? 'Source — preserve selected decoded frames' : 'Source — preserve every decoded frame') : (form.fps || '—') + ' FPS — resample' }}</p>
            </template>

            <template v-else>
                <label>Input frame project
                    <select v-model="form.project" required>
                        <option disabled value="">No input project available</option>
                        <option v-for="project in workspace.input_projects" :key="project" :value="project">{{ project }}</option>
                    </select>
                </label>
                <template v-if="stage === 'scene'">
                    <label>Scene cut threshold
                        <input v-model.number="form.threshold" required type="number" min="0.001" max="1" step="0.001" />
                    </label>
                    <p class="field-note">Lower thresholds detect more cuts. Results are saved to scenes.csv.</p>
                </template>
                <template v-else>
                    <label>Output frame folder
                        <select v-model="form.output" aria-label="Output frame folder" required>
                            <option disabled value="">Choose output folder</option>
                            <option v-for="folder in outputFolders" :key="folder" :value="folder">
                                {{ folder }}{{ folder === form.project && !workspace.output_projects.includes(folder) ? ' (new)' : '' }}
                            </option>
                            <option :value="NEW_FOLDER">Create new folder…</option>
                        </select>
                    </label>
                    <label v-if="form.output === NEW_FOLDER">New output folder
                        <input v-model.trim="form.customOutput" required maxlength="180" placeholder="video_1_anime" />
                    </label>
                    <div class="form-row">
                        <label>First frame
                            <input v-model.number="form.first_frame" required type="number" min="0"
                                :max="frameCount > 0 ? frameCount - 1 : undefined" step="1" />
                        </label>
                        <label>Last frame (inclusive)
                            <input v-model.number="form.last_frame" required type="number" :min="form.first_frame || 0"
                                :max="frameCount > 0 ? frameCount - 1 : undefined" step="1" />
                        </label>
                    </div>
                    <div class="fps-note">
                        <span class="field-note" role="status">
                            <template v-if="frameCountPending">Loading source frames…</template>
                            <template v-else-if="frameCount > 0">Available: 0–{{ frameCount - 1 }}<template v-if="validInt(form.first_frame, 0, frameCount - 1) && validInt(form.last_frame, form.first_frame, frameCount - 1)"> · {{ form.last_frame - form.first_frame + 1 }} selected</template></template>
                            <template v-else>{{ frameCountError || 'No source frames available.' }}</template>
                        </span>
                        <button type="button" class="text-button" :disabled="!frameCount || frameCountPending" @click="selectAllFrames">All frames</button>
                    </div>
                    <div class="form-row">
                        <label>Long edge (pixels)
                            <input v-model.number="form.long_edge" required type="number" min="128" max="2048" step="32" />
                        </label>
                        <label>Sampling steps
                            <input v-model.number="form.sampling_steps" required type="number" min="1" :max="MAX_SAMPLING_STEPS" step="1" />
                        </label>
                    </div>
                    <p class="field-note">Use 1024 for testing or 1920 for HD; exact dimensions depend on model alignment and source aspect ratio.</p>
                    <label>Prompt
                        <textarea v-model="form.prompt" rows="4" maxlength="16000" placeholder="Leave blank to use the C++ engine’s default cartoon prompt." />
                    </label>
                    <p :class="['field-note', { warning: workspace.output_projects.includes(outputFolder) }]">Existing frames in the selected range will be regenerated and overwritten. Frames outside the range stay unchanged.<template v-if="workspace.output_projects.includes(outputFolder)"> Keep the same source and resolution for consistent playback; rerun any previous consistency analysis after changes.</template></p>
                </template>
            </template>
            <div class="form-footer">
                <span class="small muted">{{ validation || 'Jobs run sequentially in the C++ engine.' }}</span>
                <button class="primary" type="submit" :disabled="!connected || submitting || !!validation">
                    {{ submitting ? 'Submitting…' : 'Run ' + current.name.toLowerCase() }} <span aria-hidden="true">→</span>
                </button>
            </div>
        </form>
    </section>
</template>

<style scoped>
.fps-note { display:flex; justify-content:space-between; align-items:center; flex-wrap:wrap; gap:8px; }
</style>
