<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { useFrameRange, validGeneration, generationPayload } from '../generationSettings.js'
import CommonGenerationSettings from './CommonGenerationSettings.vue'
import CooldownStatus from './CooldownStatus.vue'
import { activeState, progress } from '../workflow.js'
import FrameSequencePlayer from './FrameSequencePlayer.vue'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean,
    submitting: Boolean,
    cancelling: Boolean,
    jobs: { type: Array, default: () => [] },
    detail: Object,
    adaptive: Boolean,
    segmentation: Boolean,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'inspect'])
const adaptiveOnly = props.adaptive && !props.segmentation
const input = ref('')
const baseline = ref('')
const output = ref('')
const { first, last, frameCount, pending: rangePending, error: rangeError, valid: rangeValid, payload: rangePayload } = useFrameRange(input)
const analysis = ref(adaptiveOnly ? 768 : 640)
const coverage = ref(93)
const flux = ref(adaptiveOnly ? '' : props.adaptive ? 8 : 0)
const prompt = ref('')
const mode = ref(props.adaptive ? 'raft' : 'raft_ebsynth')
const stage = props.segmentation ? 'segmentation' : props.adaptive ? 'adaptive' : 'propagate'
const minGap = ref(adaptiveOnly ? 1 : 3)
const maxGap = ref(adaptiveOnly ? 4 : 8)
const localRisk = ref(12)
const motionThreshold = ref(6)
const preserveBackground = ref(true)
const foregroundThreshold = ref(35)
const foregroundGuard = ref(8)
const reuseRefresh = ref(true)
const compareProject = ref('')
const comparison = ref(null)
const comparisonError = ref('')
const comparing = ref(false)
let comparisonToken = 0
const report = ref(null)
const page = ref(0)
const error = ref('')
const playback = ref(false)
const revision = ref(0)
const frame = ref('')
let timer
let token = 0
let disposed = false
let controller
const workers = ref([])
const localMachine = ref('')
const workerError = ref('')
const workersReady = ref(false)
const releasingWorker = ref('')
let workerController
let workerToken = 0
const conflicts = computed(() => workers.value.filter(w =>
    w.state === 'checking' || (w.first_frame <= last.value && w.last_frame >= first.value)))
const localWorker = computed(() => workers.value.find(w => w.machine === localMachine.value &&
    w.first_frame === first.value && w.last_frame === last.value))
const workerState = w => w.offline ? 'Offline · reserved' : w.state === 'cooling' ? 'Cooling down' :
    w.state === 'checking' ? 'Checking consistency' : 'Generating'
const rangeStyle = w => {
    const total = frameCount.value || 1
    return { left: Math.max(0, 100 * w.first_frame / total) + '%',
        width: Math.min(100, 100 * (w.last_frame - w.first_frame + 1) / total) + '%' }
}
async function loadWorkers()
{
    workerController?.abort()
    const current = ++workerToken
    if (!validName.value) return
    workerController = new AbortController()
    try
    {
        const result = await api.workers(output.value, workerController.signal)
        if (disposed || current !== workerToken) return
        workers.value = result.workers
        localMachine.value = result.local_machine
        workersReady.value = true
        workerError.value = ''
    }
    catch (e)
    {
        if (disposed || current !== workerToken || e.name === 'AbortError') return
        workersReady.value = false
        workerError.value = e.message
    }
}
async function releaseWorker(worker)
{
    if (busy.value || releasingWorker.value || !worker.offline) return
    if (!window.confirm('Confirm that ' + worker.machine + ' has stopped generation. Release this offline reservation?')) return
    const target = output.value
    releasingWorker.value = worker.id
    try
    {
        await api.releaseWorker(target, worker.id)
        if (target === output.value) await loadWorkers()
    }
    catch (e)
    {
        if (target === output.value) workerError.value = e.message
    }
    finally
    {
        releasingWorker.value = ''
    }
}

function suggestedName()
{
    const base = (input.value || 'video').slice(0, 145) + (props.segmentation ? '_segmented' : props.adaptive ? '_adaptive' : mode.value === 'farneback' ? '_propagated' : '_' + mode.value)
    let name = base
    let n = 2
    while (props.workspace.output_projects.includes(name))
    {
        name = base + '_' + n++
    }
    return name
}

watch(() => props.workspace.input_projects, list =>
{
    if (!list.includes(input.value)) input.value = list[0] || ''
}, { immediate: true })

watch(input, value =>
{
    const list = props.workspace.output_projects
    baseline.value = (!props.adaptive || props.segmentation) && list.includes(value) ? value : ''
    flux.value = props.segmentation ? (baseline.value ? 0 : 8) : adaptiveOnly ? '' : baseline.value ? 0 : 1
    output.value = suggestedName()
}, { immediate: true })

watch(baseline, value =>
{
    if (props.segmentation) flux.value = value ? 0 : 8
    else if (!props.adaptive) flux.value = value ? 0 : 1
})
watch(mode, value =>
{
    if (value !== 'farneback' && analysis.value > 768) analysis.value = adaptiveOnly ? 768 : 640
    if (!props.workspace.output_projects.includes(output.value)) output.value = suggestedName()
})

const latestJob = computed(() => props.jobs.find(j => j.stage === stage && j.output === output.value))
const busy = computed(() => Boolean(latestJob.value && activeState(latestJob.value.state)))
const percentage = computed(() => latestJob.value ? progress(latestJob.value) : null)
const exists = computed(() => props.workspace.output_projects.includes(output.value))
const validName = computed(() => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(output.value))
const validInteger = (v, a, b) => Number.isInteger(v) && v >= a && v <= b
const unlimitedFlux = computed(() => adaptiveOnly && flux.value === '')
const canRun = computed(() => props.connected && !props.submitting && !busy.value &&
    input.value && validName.value && output.value !== baseline.value &&
    rangeValid.value && validGeneration() && workersReady.value && !conflicts.value.length &&
    validInteger(analysis.value, 160, mode.value === 'farneback' && !props.segmentation ? 1280 : 768) && (unlimitedFlux.value || validInteger(flux.value, 0, adaptiveOnly ? 50000 : 50)) &&
    Number.isFinite(coverage.value) && coverage.value >= 0 && coverage.value <= 100 &&
    (!props.segmentation || (validInteger(foregroundThreshold.value, 10, 90) && validInteger(foregroundGuard.value, 2, 32))) &&
    (!props.adaptive || (validInteger(minGap.value, 1, 240) &&
        validInteger(maxGap.value, minGap.value, 240) && validInteger(localRisk.value, 1, 100) &&
        Number.isFinite(motionThreshold.value) && motionThreshold.value >= 0.5 && motionThreshold.value <= 100 &&
        (Boolean(baseline.value) || unlimitedFlux.value || flux.value > 0))))
const pages = computed(() => Math.max(1, Math.ceil((report.value?.row_total || 0) / 25)))
const before = computed(() => compareProject.value || report.value?.input_project || input.value)
const beforeKind = computed(() => compareProject.value ? 'output' : 'input')
const modeName = value => ({ farneback: 'Farneback', raft: 'RAFT-Small', raft_ebsynth: 'RAFT + EbSynth' }[value || 'farneback'] || value)
const percent = v => Number.isFinite(v) ? (v * 100).toFixed(1) + '%' : '—'
const method = v => ({ reused_keyframe: 'Reused anchor', new_keyframe: 'FLUX anchor', propagated: 'Motion warp', ebsynth_repair: 'EbSynth repair', adaptive_keyframe: 'Adaptive FLUX anchor', segmented_reused_anchor: 'Reused refresh' }[v] || v)
const triggerName = value => ({ scene_start: 'Scene start', local_warp_risk: 'Local warp risk', local_displacement: 'Local motion', low_anchor_coverage: 'Low coverage', max_anchor_gap: 'Max gap' }[value] || '—')
const selected = computed(() => report.value?.rows.find(row => row.name === frame.value) || report.value?.rows[0])
const log = computed(() => props.detail?.id === latestJob.value?.id ? props.detail?.log : '')

async function load()
{
    controller?.abort()
    const current = ++token
    if (!validName.value) return
    controller = new AbortController()
    try
    {
        const data = await (props.segmentation ? api.segmentation : props.adaptive ? api.adaptive : api.propagation)(output.value, page.value * 25, 25, controller.signal)
        if (disposed || current !== token) return
        report.value = data
        error.value = ''
        if (page.value >= pages.value) page.value = pages.value - 1
    }
    catch (e)
    {
        if (disposed || current !== token || e.name === 'AbortError') return
        if (e.status === 404) report.value = null
        else error.value = e.message
    }
}

watch(output, () =>
{
    report.value = null
    workers.value = []
    workersReady.value = false
    workerError.value = ''
    loadWorkers()
    comparisonToken++
    comparison.value = null
    comparisonError.value = ''
    comparing.value = false
    compareProject.value = ''
    page.value = 0
    playback.value = false
    frame.value = ''
    error.value = ''
    load()
})
watch(page, load)
watch(() => latestJob.value?.state, (state, previous) =>
{
    if (state && state !== previous && !activeState(state)) revision.value++
    load()
})
watch(() => report.value?.output_project, value =>
{
    if (!value) return
    if (props.segmentation)
    {
        const candidates = props.workspace.output_projects.filter(n => n !== value && n.startsWith(report.value.input_project + '_adaptive'))
        compareProject.value = candidates.sort((a,b) => a.localeCompare(b, undefined, { numeric: true })).at(-1) || report.value.baseline_project || ''
        return
    }
    const old = report.value.input_project + (props.adaptive && props.workspace.output_projects.includes(report.value.input_project + '_raft_ebsynth') ? '_raft_ebsynth' : '_propagated')
    compareProject.value = props.workspace.output_projects.includes(old) && old !== value
        ? old : (report.value.baseline_project || '')
})
watch(compareProject, () =>
{
    comparisonToken++
    comparison.value = null
    comparisonError.value = ''
    comparing.value = false
    revision.value++
})

function pairIdentity(rows)
{
    return rows.map(r => String(r.previous_frame) + ':' + String(r.frame)).join(',')
}

async function compareScores()
{
    if (!compareProject.value || !report.value?.complete) return
    const current = ++comparisonToken
    const source = report.value.input_project
    const target = report.value.output_project
    const old = compareProject.value
    comparing.value = true
    comparison.value = null
    comparisonError.value = ''
    try
    {
        const [a, b] = await Promise.all([
            api.consistency(source, old, 0, 200, 'all'),
            api.consistency(source, target, 0, 200, 'all'),
        ])
        if (disposed || current !== comparisonToken) return
        const comparable = a.complete && b.complete &&
            a.analysis_edge === b.analysis_edge && a.threshold === b.threshold &&
            a.total_pairs === b.total_pairs && a.matched_frames === b.matched_frames &&
            a.total_pairs > 0 && a.total_pairs <= 200 &&
            a.rows.length === a.total_pairs && b.rows.length === b.total_pairs &&
            pairIdentity(a.rows) === pairIdentity(b.rows) &&
            Number.isFinite(a.mean_score) && Number.isFinite(b.mean_score)
        if (!comparable)
        {
            comparisonError.value = 'Use completed consistency reports with the same frame pairs and settings (up to 200 pairs).'
            return
        }
        comparison.value = { before: a.mean_score, after: b.mean_score, delta: b.mean_score - a.mean_score, pairs: a.total_pairs }
    }
    catch (e)
    {
        if (!disposed && current === comparisonToken)
            comparisonError.value = e.status === 404 ? 'Run consistency analysis on both compared projects first.' : e.message
    }
    finally
    {
        if (!disposed && current === comparisonToken) comparing.value = false
    }
}

function run()
{
    if (!canRun.value) return
    // Do not keep a stale playback manifest/score comparison when the same
    // folder receives another range.
    playback.value = false
    comparisonToken++
    comparison.value = null
    comparisonError.value = ''
    comparing.value = false
    frame.value = ''
    page.value = 0
    emit('submit', {
        stage, project: input.value, baseline: baseline.value,
        output: output.value, max_frames: 0, ...rangePayload(), ...generationPayload(),
        analysis_edge: analysis.value, propagation_coverage: coverage.value / 100,
        max_flux_calls: unlimitedFlux.value ? 'unlimited' : flux.value, prompt: prompt.value, motion_mode: mode.value,
        ...(props.adaptive ? {
            min_anchor_gap: minGap.value, max_anchor_gap: maxGap.value,
            local_risk_threshold: localRisk.value / 100, motion_threshold_px: motionThreshold.value,
            preserve_background: preserveBackground.value,
        } : {}),
        ...(props.segmentation ? {
            foreground_threshold: foregroundThreshold.value / 100,
            foreground_guard: foregroundGuard.value,
            reuse_refresh: reuseRefresh.value,
        } : {}),
    })
}
function openPlayback()
{
    playback.value = true
    revision.value++
}

onMounted(() =>
{
    load()
    loadWorkers()
    timer = setInterval(() =>
    {
        load()
        loadWorkers()
    }, 2000)
})
onUnmounted(() =>
{
    disposed = true
    clearInterval(timer)
    controller?.abort()
    workerController?.abort()
})
</script>

<template>
    <div class="propagation">
        <div class="prop-grid">
            <section class="panel">
                <div class="panel-heading">
                    <div><h2>{{ segmentation ? 'Layered generation' : adaptive ? 'Adaptive anchor generation' : 'Scene-anchored generation' }}</h2><p>{{ segmentation ? 'CPU semantic masks separate moving objects from reliable background.' : adaptive ? 'Refresh FLUX anchors when local motion or warp risk becomes large.' : 'One FLUX anchor per scene. Source motion drives the remaining frames.' }}</p></div>
                </div>
                <form class="prop-body" @submit.prevent="run">
                    <div class="prop-fields">
                        <label>Original project<select v-model="input" :disabled="busy"><option v-for="name in workspace.input_projects" :key="name">{{ name }}</option></select></label>
                        <label>{{ segmentation ? 'FLUX donor project' : adaptive ? 'Initial scene anchors' : 'Reuse FLUX keyframes' }}<select v-model="baseline" :disabled="busy"><option value="">Generate new anchors</option><option v-for="name in workspace.output_projects" :key="name">{{ name }}</option></select></label>
                        <label class="wide">Motion engine
                            <select v-model="mode" :disabled="busy">
                                <option value="farneback">Farneback — classical optical flow</option>
                                <option value="raft">RAFT-Small — learned optical flow</option>
                                <option v-if="!adaptive" value="raft_ebsynth">RAFT + EbSynth — selective patch reconstruction</option>
                            </select>
                        </label>
                        <label class="wide">Output project<input v-model.trim="output" :disabled="busy" required /></label>
                        <label class="wide">Use existing output folder
                            <select :value="exists ? output : ''" :disabled="busy" @change="output = $event.target.value || suggestedName()">
                                <option value="">Create a new folder (recommended)</option>
                                <option v-for="name in workspace.output_projects" :key="name" :value="name" :disabled="name === baseline">{{ name }}</option>
                            </select>
                        </label>
                        <p v-if="output === baseline && output" class="wide small error-box">Output must be different from the donor project.</p>
                        <p v-else-if="exists" class="wide small muted">Only frames {{ first }}–{{ last }} will be generated and existing files in that range overwritten. All other frames stay unchanged. Use the same source and resolution.<template v-if="report?.width && report?.height"> Existing output: {{ report.width }} × {{ report.height }}.</template></p>
                        <CommonGenerationSettings class="wide" v-model:first-frame="first" v-model:last-frame="last"
                            :frame-count="frameCount" :pending="rangePending" :error="rangeError" :disabled="busy" anchor-mode
                            scope-note="The first selected frame starts a new anchor. Source frame numbers are preserved." />
                        <label>Motion analysis edge<input v-model.number="analysis" type="number" min="160" :max="mode === 'farneback' && !segmentation ? 1280 : 768" :disabled="busy" /></label>
                        <label>Reliable coverage threshold (%)<input v-model.number="coverage" type="number" min="0" max="100" :disabled="busy" /></label>
                        <label>Max new FLUX calls{{ adaptiveOnly ? ' (blank = unlimited)' : '' }}<input v-model.number="flux" type="number" min="0" :max="adaptiveOnly ? 50000 : 50" :placeholder="adaptiveOnly ? 'Unlimited' : undefined" :disabled="busy" /></label>
                        <template v-if="adaptive">
                            <label>Min anchor gap (frames)<input v-model.number="minGap" type="number" min="1" max="240" :disabled="busy" /></label>
                            <label>Max anchor gap (frames)<input v-model.number="maxGap" type="number" :min="minGap" max="240" :disabled="busy" /></label>
                            <label>Local risk threshold (%)<input v-model.number="localRisk" type="number" min="1" max="100" :disabled="busy" /></label>
                            <label>Local motion threshold (px / 640)<input v-model.number="motionThreshold" type="number" min="0.5" max="100" step="0.5" :disabled="busy" /></label>
                            <label class="wide preserve-option"><input v-model="preserveBackground" type="checkbox" :disabled="busy" /> Preserve stable background when refreshing anchors</label>
                        </template>
                        <template v-if="segmentation">
                            <label>Foreground confidence (%)<input v-model.number="foregroundThreshold" type="number" min="10" max="90" :disabled="busy" /></label>
                            <label>Silhouette guard (px / 640)<input v-model.number="foregroundGuard" type="number" min="2" max="32" :disabled="busy" /></label>
                            <label class="wide preserve-option"><input v-model="reuseRefresh" type="checkbox" :disabled="busy" /> Use matching donor frames for adaptive refreshes before calling FLUX</label>
                        </template>
                        <label class="wide">Prompt for new anchors (optional)<textarea v-model="prompt" rows="2" :disabled="busy" placeholder="Default illustration prompt"></textarea></label>
                    </div>
                    <section class="shared-workers">
                        <div class="worker-title"><strong>Shared output workers</strong><span class="small muted">{{ workers.length }} reserved</span></div>
                        <p v-if="workerError" class="small error-box">{{ workerError }}</p>
                        <p v-else-if="!workersReady" class="small muted">Checking shared folder…</p>
                        <template v-else>
                            <div v-if="frameCount" class="allocation-track">
                                <span v-for="(worker, index) in workers" :key="worker.id" class="allocation-segment"
                                    :class="{ 'offline-segment': worker.offline, 'checking-segment': worker.state === 'checking' }"
                                    :style="{ ...(worker.state === 'checking' ? { left: '0%', width: '100%' } : rangeStyle(worker)), backgroundColor: ['#65ae96', '#7098ce', '#bd9d64', '#a58cc9'][index % 4] }"
                                    :title="worker.machine + ': ' + worker.first_frame + '–' + worker.last_frame"></span>
                                <span class="allocation-selected" :style="rangeStyle({ first_frame: first, last_frame: last })"></span>
                            </div>
                            <div v-if="frameCount" class="worker-title small muted"><span>0</span><span>{{ frameCount - 1 }}</span></div>
                            <p v-if="!workers.length" class="small muted">No active reservations. Your selected range is available.</p>
                            <article v-for="worker in workers" :key="worker.id" class="worker-card">
                                <div class="worker-title"><strong>{{ worker.machine }}<template v-if="worker.machine === localMachine"> · Local</template></strong><span :class="worker.offline ? 'prop-review' : 'prop-pass'" class="small">{{ workerState(worker) }}</span></div>
                                <p class="small muted">{{ worker.gpu }} · {{ worker.cpu }}</p>
                                <div class="worker-title small"><span>Frames {{ worker.first_frame }}–{{ worker.last_frame }}</span><span>{{ worker.progress }} / {{ worker.last_frame - worker.first_frame + 1 }}</span></div>
                                <div class="progress-track"><div :style="{ width: Math.min(100, 100 * worker.progress / (worker.last_frame - worker.first_frame + 1)) + '%' }"></div></div>
                                <p class="small muted">{{ worker.feature }}<template v-if="worker.long_edge"> · {{ worker.long_edge }} px · {{ worker.sampling_steps }} steps</template><template v-if="worker.motion_mode"> · {{ modeName(worker.motion_mode) }}</template></p>
                                <button v-if="worker.offline" type="button" class="secondary small-button" :disabled="busy || !!releasingWorker" @click="releaseWorker(worker)">Release offline reservation</button>
                            </article>
                            <p v-if="conflicts.length && !busy" class="small error-box">Selected range overlaps {{ conflicts.map(w => w.machine + ' (' + w.first_frame + '–' + w.last_frame + ')').join(', ') }}. Choose a free range or wait.</p>
                        </template>
                    </section>
                    <p v-if="segmentation" class="muted small">Requires scenes.csv and the CPU segmentation weights installed by install_library.sh. Use a matching FLUX donor to test with zero new FLUX calls. Masks are conservative estimates; missing donor frames or budget can leave regions requiring review.</p>
                    <p v-else-if="adaptive" class="muted small">Requires scenes.csv. The FLUX limit includes new scene starts; remaining calls are used for adaptive refreshes. A local-risk threshold is a heuristic, not accuracy. Exact duplicates normally reuse their output unless a refresh is already pending.</p>
                    <p v-else class="muted small">Requires scenes.csv. Reuse reads only the first frame of each scene and preserves its resolution. Missing anchors require FLUX budget. RAFT runs separately from FLUX. EbSynth reconstructs only risky moving regions; synthesized pixels remain flagged for review.</p>
                    <div class="prop-actions">
                        <button type="button" class="secondary" :disabled="busy" @click="output = suggestedName()">New output name</button>
                        <button class="primary" :disabled="!canRun">{{ segmentation ? 'Run layered generation' : adaptive ? 'Run adaptive keyframes' : 'Run propagation' }}</button>
                    </div>

                </form>
            </section>
            <section class="panel">
                <div class="panel-heading"><div><h2>Worker progress</h2><p>{{ segmentation ? 'Segmentation → layered motion → consistency check' : adaptive ? 'Adaptive generation → consistency check' : 'Propagation → consistency check' }}</p></div><span v-if="latestJob" class="muted small">{{ latestJob.state }}</span></div>
                <div class="prop-body">
                    <div class="progress-heading"><strong>{{ busy ? latestJob.state : (latestJob?.state || report?.phase || 'Ready') }}</strong><span>{{ latestJob?.progress_current ?? report?.processed_frames ?? 0 }}/{{ latestJob?.progress_total ?? report?.total_frames ?? 0 }} frames</span></div>
                    <div class="progress-track"><div :style="{ width: (percentage ?? (report?.complete ? 100 : 0)) + '%' }"></div></div>
                    <div v-if="report?.phase === 'checking'" class="small muted">All frames saved. Running temporal consistency analysis.</div>
                    <CooldownStatus :job="latestJob" />
                    <div v-if="latestJob" class="prop-actions">
                        <button class="secondary" @click="emit('select', latestJob.id)">View worker log</button>
                        <button v-if="busy" class="secondary" :disabled="cancelling" @click="emit('cancel', latestJob.id)">Cancel</button>
                    </div>
                    <pre v-if="log" class="prop-log">{{ log }}</pre>
                    <p v-if="error || report?.error" class="error-box">{{ error || report.error }}</p>
                </div>
            </section>
        </div>

        <section v-if="report" class="panel">
            <div class="panel-heading">
                <div><h2>{{ report.output_project }}</h2><p>{{ report.width || '—' }} × {{ report.height || '—' }} · Last motion settings: {{ modeName(report.motion_mode) }} · Coverage is a motion-confidence heuristic, not visual accuracy.</p></div>
                <button class="secondary small-button" @click="load">Refresh</button>
            </div>
            <div class="prop-body">
                <p class="small muted">Project report · {{ report.row_total }} frames<template v-if="report.source_frames"> / {{ report.source_frames }} source frames</template><template v-if="report.first_frame != null"> · Frame indices {{ report.first_frame }}–{{ report.last_frame }}</template></p>
                <div class="prop-metrics">
                    <div class="stat"><span>FLUX-generated anchors</span><strong>{{ report.flux_calls }}</strong></div>
                    <div class="stat"><span>Reused anchors</span><strong>{{ report.reused_keyframes }}</strong></div>
                    <div class="stat"><span>Propagated frames</span><strong>{{ report.propagated_frames }}</strong></div>
                    <div class="stat"><span>Review required</span><strong>{{ report.review }}</strong></div>
                    <div class="stat"><span>RAFT flow pairs</span><strong>{{ report.raft_pair_calls ?? '—' }}</strong></div>
                    <div v-if="adaptive" class="stat"><span>Adaptive FLUX anchors</span><strong>{{ report.adaptive_keyframes ?? 0 }}</strong></div>
                    <div v-else class="stat"><span>EbSynth repaired frames</span><strong>{{ report.ebsynth_calls ?? 0 }}</strong></div>
                    <div class="stat"><span>Frame processing time</span><strong>{{ Number.isFinite(report.generation_seconds) ? report.generation_seconds.toFixed(1) + ' s' : '—' }}</strong></div>
                    <div v-if="adaptive" class="stat"><span>Budget-limited frames</span><strong>{{ report.budget_limited_frames ?? 0 }}</strong></div>
                    <div v-else class="stat"><span>EbSynth time</span><strong>{{ Number.isFinite(report.ebsynth_seconds) ? report.ebsynth_seconds.toFixed(1) + ' s' : '—' }}</strong></div>
                    <template v-if="segmentation">
                        <div class="stat"><span>CPU mask calls</span><strong>{{ report.segmentation_calls ?? '—' }}</strong></div>
                        <div class="stat"><span>Reused refreshes</span><strong>{{ report.reused_refreshes ?? 0 }}</strong></div>
                        <div class="stat"><span>Mask inference time</span><strong>{{ Number.isFinite(report.segmentation_seconds) ? report.segmentation_seconds.toFixed(1) + ' s' : '—' }}</strong></div>
                    </template>
                </div>
                <p v-if="adaptive && busy && localWorker?.max_flux_calls != null" class="small">Current job FLUX budget: {{ localWorker.flux_calls }} / {{ localWorker.unlimited_flux_calls ? 'Unlimited' : localWorker.max_flux_calls }} · Reserved scene calls: {{ localWorker.reserved_scene_calls }}</p>
                <p v-if="adaptive" class="small muted">Project frames deferred by min gap: {{ report.deferred_frames ?? 0 }}</p>
                <p v-if="report.invalid_report_rows" class="small error-box">{{ report.invalid_report_rows }} incomplete CSV records are excluded. Regenerate those frames.</p>
                <p v-if="report.frame_metrics_complete === false" class="small muted">Some older frames have no per-frame timing or inference counters. Unavailable totals are shown as —.</p>
                <p v-if="adaptive && report.anchor_frames?.length" class="small muted">Anchor frames: {{ report.anchor_frames.slice(0, 40).join(', ') }}{{ report.anchor_frames.length > 40 ? '…' : '' }}</p>
                <p v-if="adaptive && report.budget_limited_frames" class="small error-box">Some project frames needed a new anchor but the budget was reserved or exhausted when they were generated.</p>
                <p v-if="report.complete" class="small muted">{{ report.processed_frames - report.flux_calls }} current project frames were reused or propagated without a new FLUX call.</p>
                <p v-if="report.consistency" class="small">Temporal recheck: {{ report.consistency.mean_score?.toFixed(1) ?? '—' }}/100 · {{ report.consistency.pass }} pass · {{ report.consistency.review }} review · {{ report.consistency.uncertain }} uncertain</p>
                <label class="small">Compare against
                    <select v-model="compareProject">
                        <option value="">Original video frames</option>
                        <option v-for="name in workspace.output_projects.filter(n => n !== report.output_project)" :key="name" :value="name">{{ name }}</option>
                    </select>
                </label>
                <div class="prop-actions">
                    <button class="secondary" :disabled="!compareProject || !report.complete || comparing" @click="compareScores">{{ comparing ? 'Comparing…' : 'Compare scores' }}</button>
                    <button class="secondary" :disabled="!report.complete" @click="emit('inspect', { input: report.input_project, output: report.output_project })">View consistency & correction</button>
                    <button class="primary" :disabled="!report.processed_frames" @click="openPlayback">Compare playback</button>
                </div>
                <p v-if="comparisonError" class="small muted">{{ comparisonError }}</p>
                <p v-if="comparison" class="small">
                    Same {{ comparison.pairs }} pairs: {{ comparison.before.toFixed(1) }} → {{ comparison.after.toFixed(1) }}/100
                    ({{ comparison.delta >= 0 ? '+' : '' }}{{ comparison.delta.toFixed(1) }} score points; not a measured accuracy percentage).
                </p>
                <div v-if="playback">
                    <FrameSequencePlayer :source-project="report.input_project" :input-project="before" :output-project="report.output_project"
                        :input-kind="beforeKind" :first-label="beforeKind === 'output' ? compareProject : 'Original'"
                        :second-label="segmentation ? 'Layered generation' : adaptive ? 'Adaptive keyframes' : modeName(report.motion_mode)" :initial-frame="frame" :revision="revision" />
                </div>
                <div class="analysis-table-wrap">
                    <table class="scene-table analysis-table">
                        <thead><tr><th>Frame</th><th>Anchor</th><th>Method</th><th>Coverage</th><th>Background lock</th><template v-if="adaptive"><th>Trigger</th><th>Gap</th><th>Local risk</th><th>Local motion</th><th>Retained background</th></template><template v-else><th>History</th><th>EbSynth area</th></template><template v-if="segmentation"><th>Foreground</th><th>Protected</th><th>Layer conflict</th></template><th>Status</th></tr></thead>
                        <tbody><tr v-for="row in report.rows" :key="row.name" :class="{ 'analysis-selected': selected?.name === row.name }" @click="frame = row.name">
                            <td>{{ row.frame }}</td><td>{{ row.anchor_frame }}</td><td>{{ method(row.method) }}</td><td>{{ percent(row.coverage) }}</td>
                            <td>{{ percent(row.background_lock) }}</td><template v-if="adaptive"><td>{{ triggerName(row.trigger) }}{{ row.budget_limited ? ' · budget' : row.anchor_deferred ? ' · deferred' : '' }}</td><td>{{ row.age_before }}</td><td>{{ percent(row.local_risk) }}</td><td>{{ percent(row.local_motion) }}</td><td>{{ percent(row.retained_background) }}</td></template><template v-else><td>{{ percent(row.history_coverage) }}</td><td>{{ row.ebsynth_applied ? percent(row.synthesis_fraction) : '—' }}</td></template><template v-if="segmentation"><td>{{ percent(row.foreground_fraction) }}</td><td>{{ percent(row.protected_fraction) }}</td><td>{{ percent(row.layer_conflict) }}</td></template><td :class="row.status === 'review' ? 'prop-review' : 'prop-pass'">{{ row.status }}</td>
                        </tr></tbody>
                    </table>
                </div>
                <div class="prop-actions"><button class="secondary" :disabled="page === 0" @click="page--">Previous</button><span class="small muted">{{ page + 1 }} / {{ pages }}</span><button class="secondary" :disabled="page + 1 >= pages" @click="page++">Next</button></div>
                <div v-if="selected" class="prop-preview">
                    <figure><figcaption>Source · {{ selected.name }}</figcaption><img :src="api.frame('input', report.input_project, selected.name)" alt="Original frame" /></figure>
                    <figure><figcaption>Propagated · {{ selected.status }}</figcaption><img :src="api.frame('output', report.output_project, selected.name)" alt="Propagated frame" /></figure>
                    <figure v-if="segmentation && selected.mask_preview" class="mask-preview"><figcaption>Semantic mask · green = foreground · amber = protection margin · blue = reliable background candidate</figcaption><img :src="api.segmentationMask(report.output_project, selected.name)" alt="Foreground and background mask" /></figure>
                </div>
            </div>
        </section>
    </div>
</template>

<style scoped>
.propagation { display: grid; gap: 16px; }
.prop-grid { display: grid; grid-template-columns: minmax(0, 1.25fr) minmax(0, 1fr); gap: 16px; }
.prop-body { padding: 20px; display: grid; gap: 16px; min-width: 0; }
.prop-fields { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 14px; }
.prop-fields label, .prop-body > label { display: grid; gap: 7px; font-size: 12px; color: var(--text); }
.prop-fields .wide { grid-column: 1 / -1; }
.prop-fields label.preserve-option { display: flex; align-items: center; gap: 8px; }
.preserve-option input { width: auto; accent-color: #92d4bc; }
.prop-metrics { display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); gap: 12px; }
.prop-actions { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; justify-content: space-between; }
.prop-log { white-space: pre-wrap; overflow-wrap: anywhere; overflow: auto; max-height: 350px; font-size: 12px; background: #11161d; padding: 12px; border-radius: 6px; }
.prop-preview { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 12px; }
.mask-preview { grid-column: 1 / -1; max-width: 800px; }
.prop-preview figure { margin: 0; }
.prop-preview img { width: 100%; height: auto; border-radius: 6px; display: block; }
.prop-preview figcaption { font-size: 12px; color: var(--muted); margin-bottom: 8px; }
.shared-workers { display: grid; gap: 10px; border: 1px solid #395c59; border-radius: 8px; background: #17252a; padding: 13px; }
.worker-title { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
.shared-workers p { margin: 0; }
.worker-card { display: grid; gap: 7px; border: 1px solid var(--border); border-radius: 6px; padding: 10px; min-width: 0; background: #141d24; overflow-wrap: anywhere; }
.allocation-track { height: 18px; position: relative; background: #303945; border-radius: 4px; overflow: hidden; }
.allocation-segment, .allocation-selected { position: absolute; top: 0; height: 100%; }
.allocation-selected { border: 2px solid #e3f2f0; border-radius: 3px; pointer-events: none; z-index: 1; }
.offline-segment { opacity: .55; background-image: repeating-linear-gradient(135deg, transparent 0 4px, #1118 4px 8px); }
.checking-segment { opacity: .65; }
.prop-pass { color: #92d4bc; }
.prop-review { color: #ecbc91; }
@media (max-width: 1000px) { .prop-grid { grid-template-columns: 1fr; } .prop-metrics { grid-template-columns: repeat(2, 1fr); } }
@media (max-width: 550px) { .prop-fields, .prop-preview { grid-template-columns: 1fr; } }
</style>
