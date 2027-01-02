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
    preset: Object,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'inspect'])
const input = ref(props.preset?.input || '')
const baseline = ref(props.preset?.baseline || '')
const output = ref('')
const selection = ref(props.preset?.frame || 'all')
const maxRepairs = ref(0)
const allowFlux = ref(false)
const maxFlux = ref(2)
const { first, last, frameCount, pending: rangePending, error: rangeError, valid: rangeValid, payload: rangePayload, contains: rangeContains } = useFrameRange(input, 0)
const prompt = ref('')
const baselineReport = ref(null)
const reviewPage = ref(0)
const reviewSize = 25
const report = ref(null)
const page = ref(0)
const pageSize = 25
const error = ref('')
const baselineError = ref('')
const loading = ref(false)
const baselineLoading = ref(false)
const playback = ref(false)
const revision = ref(0)
const initialFrame = ref('')
const selectedRow = ref('')
let baselineToken = 0
let reportToken = 0
let timer
let disposed = false
let baselineController
let reportController

const outputExists = computed(() => props.workspace.output_projects.includes(output.value))
const latestJob = computed(() => props.jobs.find(j =>
    j.stage === 'correction' && j.output === output.value &&
    j.project === input.value && j.baseline === baseline.value))
const busy = computed(() => Boolean(latestJob.value && activeState(latestJob.value.state)))
const jobProgress = computed(() => latestJob.value ? progress(latestJob.value) : null)
const log = computed(() => props.detail?.id === latestJob.value?.id ? props.detail?.log : '')
const score = value => value == null || !Number.isFinite(value) ? '—' : value.toFixed(1)
const reportPages = computed(() => Math.max(1, Math.ceil((report.value?.row_total || 0) / pageSize)))
const reviewPages = computed(() => Math.max(1, Math.ceil((baselineReport.value?.filtered_total || 0) / reviewSize)))
const inspected = computed(() => report.value?.rows.find(row => row.name === selectedRow.value) ?? report.value?.rows[0] ?? null)
const validOutput = computed(() => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(output.value))
const reportMatches = computed(() => report.value &&
    report.value.input_project === input.value && report.value.baseline_project === baseline.value)
const canRun = computed(() => props.connected && !props.submitting && !busy.value &&
    input.value && baseline.value && validOutput.value && !outputExists.value &&
    output.value !== baseline.value && baselineReport.value?.complete &&
    baselineReport.value.review > 0 && !baselineLoading.value &&
    rangeValid.value && validGeneration({ edge: false, flux: allowFlux.value }) &&
    (selection.value === 'all' || (/^frame_\d{8}\.png$/.test(selection.value) && rangeContains(Number(selection.value.slice(6, 14))))))

function suggestedName()
{
    if (!baseline.value) return ''
    const base = (baseline.value.slice(0, 155) + '_corrected')
    let name = base
    let i = 2
    while (props.workspace.output_projects.includes(name))
    {
        name = base + '_' + i++
    }
    return name
}

watch(() => props.workspace.input_projects, list =>
{
    if (!list.includes(input.value)) input.value = list[0] || ''
}, { immediate: true })
watch([input, () => props.workspace.output_projects], ([source, list]) =>
{
    if (!list.includes(baseline.value)) baseline.value = list.includes(source) ? source : list[0] || ''
}, { immediate: true })
watch(baseline, (value, old) =>
{
    output.value = suggestedName()
    if (old !== undefined && old !== value) selection.value = 'all'
    reviewPage.value = 0
}, { immediate: true })

async function loadBaseline()
{
    baselineController?.abort()
    const token = ++baselineToken
    baselineError.value = ''
    if (!input.value || !baseline.value)
    {
        baselineReport.value = null
        baselineLoading.value = false
        return
    }
    baselineController = new AbortController()
    baselineLoading.value = true
    try
    {
        const data = await api.consistency(input.value, baseline.value, reviewPage.value * reviewSize, reviewSize, 'review', baselineController.signal)
        if (disposed || token !== baselineToken) return
        baselineReport.value = data
        if (reviewPage.value >= reviewPages.value) reviewPage.value = reviewPages.value - 1
    }
    catch (err)
    {
        if (disposed || token !== baselineToken || err.name === 'AbortError') return
        baselineReport.value = null
        baselineError.value = err.status === 404 ? 'Run consistency analysis on this baseline first.' : err.message
    }
    finally
    {
        if (!disposed && token === baselineToken) baselineLoading.value = false
    }
}

async function loadReport()
{
    reportController?.abort()
    const token = ++reportToken
    error.value = ''
    if (!validOutput.value)
    {
        loading.value = false
        return
    }
    loading.value = true
    reportController = new AbortController()
    try
    {
        const data = await api.correction(output.value, page.value * pageSize, pageSize, reportController.signal)
        if (disposed || token !== reportToken) return
        report.value = data
        if (page.value >= reportPages.value) page.value = reportPages.value - 1
    }
    catch (err)
    {
        if (disposed || token !== reportToken || err.name === 'AbortError') return
        if (err.status === 404) report.value = null
        else error.value = err.message
    }
    finally
    {
        if (!disposed && token === reportToken) loading.value = false
    }
}

watch([input, baseline], () =>
{
    baselineReport.value = null
    reviewPage.value = 0
    loadBaseline()
}, { immediate: true })
watch(reviewPage, loadBaseline)
watch(output, () =>
{
    reportController?.abort()
    report.value = null
    playback.value = false
    selectedRow.value = ''
    initialFrame.value = ''
    page.value = 0
    loadReport()
}, { immediate: true })
watch(page, loadReport)
watch(() => latestJob.value?.id, id => { if (id != null) emit('select', id) }, { immediate: true })
watch(() => latestJob.value?.state, (state, previous) =>
{
    if (state && state !== previous && !activeState(state)) loadReport()
})
watch(() => report.value?.complete, complete =>
{
    if (complete) revision.value++
})
onMounted(() =>
{
    timer = setInterval(() =>
    {
        if (!loading.value && props.connected && validOutput.value && (busy.value || outputExists.value)) loadReport()
    }, 2000)
})
onUnmounted(() =>
{
    disposed = true
    clearInterval(timer)
    baselineController?.abort()
    reportController?.abort()
})

function run()
{
    if (!canRun.value) return
    if (allowFlux.value && !window.confirm('Allow up to ' + maxFlux.value + ' FLUX fallback calls? Each may take time and use the GPU.')) return
    playback.value = false
    emit('submit', {
        stage: 'correction', project: input.value, baseline: baseline.value,
        output: output.value, selected_frame: selection.value,
        max_repairs: selection.value === 'all' ? Number(maxRepairs.value) : 1,
        max_flux_calls: allowFlux.value ? Number(maxFlux.value) : 0,
        ...rangePayload(), ...generationPayload({ edge: false, flux: allowFlux.value }),
        prompt: allowFlux.value ? prompt.value : '',
    })
}

function play(row)
{
    initialFrame.value = row?.name || ''
    revision.value++
    playback.value = true
}
</script>

<template>
    <div class="consistency-layout">
        <div class="consistency-top">
            <section class="panel">
                <div class="panel-heading"><div><h2>Repair settings</h2><p>Keep the baseline intact. Write accepted repairs into a new project.</p></div><code class="module-name">FrameCorrectionEngine</code></div>
                <form class="stage-form" @submit.prevent="run">
                    <div class="form-row">
                        <label>Original project<select v-model="input" required><option disabled value="">Select project</option><option v-for="p in workspace.input_projects" :key="p">{{ p }}</option></select></label>
                        <label>Baseline project<select v-model="baseline" required><option disabled value="">Select project</option><option v-for="p in workspace.output_projects" :key="p">{{ p }}</option></select></label>
                    </div>
                    <label>Corrected project name<input v-model.trim="output" list="correction-projects" required maxlength="180" pattern="[A-Za-z0-9_-][A-Za-z0-9_.-]*"><datalist id="correction-projects"><option v-for="p in workspace.output_projects" :key="p" :value="p"></option></datalist></label>
                    <p v-if="outputExists" class="field-note">Existing project: report/playback only. Use a new name to run another repair.</p>
                    <div class="correction-baseline">
                        <span v-if="baselineLoading" class="small muted">Loading baseline report…</span>
                        <span v-else-if="baselineError" class="small warning">{{ baselineError }}</span>
                        <span v-else-if="baselineReport" class="small">{{ baselineReport.review }} Review · {{ score(baselineReport.mean_score) }}/100 · {{ baselineReport.complete ? 'Complete' : 'Partial report' }}</span>
                        <button type="button" class="secondary small-button" @click="loadBaseline">Refresh baseline</button>
                    </div>
                    <label>Repair target<select v-model="selection" :disabled="!baselineReport?.complete">
                        <option value="all">All review frames</option>
                        <option v-if="selection !== 'all' && !baselineReport?.rows.some(row => row.name === selection)" :value="selection">{{ selection }}</option>
                        <option v-for="row in baselineReport?.rows || []" :key="row.name" :value="row.name">{{ row.name }} · {{ score(row.score) }}</option>
                    </select></label>
                    <div v-if="reviewPages > 1" class="correction-actions"><button type="button" class="secondary small-button" :disabled="reviewPage === 0" @click="reviewPage--">Previous targets</button><span class="small muted">{{ reviewPage + 1 }}/{{ reviewPages }}</span><button type="button" class="secondary small-button" :disabled="reviewPage + 1 >= reviewPages" @click="reviewPage++">More targets</button></div>
                    <label v-if="selection === 'all'">Max repair targets (0 = all)<input v-model.number="maxRepairs" type="number" min="0" max="50000" step="1" required></label>
                    <label class="analysis-check"><input type="checkbox" v-model="allowFlux"> Allow FLUX fallback for unresolved frames</label>
                    <CommonGenerationSettings v-model:first-frame="first" v-model:last-frame="last"
                        :frame-count="frameCount" :pending="rangePending" :error="rangeError" :disabled="busy"
                        fixed-resolution :no-flux="!allowFlux" repair
                        scope-note="Repair only selected Review frames within this range. Other baseline frames are copied unchanged." />
                    <template v-if="allowFlux">
                        <label>Maximum FLUX calls<input v-model.number="maxFlux" type="number" min="1" max="50" step="1" required></label>
                        <label>Generation prompt override (optional)<textarea v-model="prompt" maxlength="16000" placeholder="Uses the baseline batch prompt if empty."></textarea></label>
                    </template>
                    <p class="small muted">The engine tries motion warping first. It checks both neighboring pairs and keeps the old frame when confidence or improvement is insufficient.</p>
                    <div class="form-footer"><span class="small muted">No deletion of the baseline.</span><button type="submit" class="primary" :disabled="!canRun">{{ selection === 'all' ? 'Auto Fix All' : 'Fix Selected Frame' }}</button></div>
                </form>
            </section>
            <section class="panel analysis-job">
                <div class="panel-heading"><div><h2>Correction progress</h2><p>Native C++ worker</p></div><span v-if="latestJob" class="status" :class="latestJob.state">{{ latestJob.state }}</span></div>
                <div v-if="latestJob" class="job-detail">
                    <div class="progress-heading"><strong>Job #{{ latestJob.id }}</strong><span>{{ latestJob.progress_current }} / {{ latestJob.progress_total || '—' }} targets</span></div>
                    <div class="progress-track"><div :class="{ indeterminate: jobProgress === null && busy }" :style="{ width: (jobProgress ?? 0) + '%' }"></div></div>
                    <CooldownStatus :job="latestJob" />
                    <div class="job-footer"><span class="small muted">{{ reportMatches ? report.phase : jobProgress === null ? 'Waiting for worker' : jobProgress + '%' }}</span><button v-if="busy" class="danger small-button" :disabled="cancelling || latestJob.state === 'cancelling'" @click="emit('cancel', latestJob.id)">Cancel</button></div>
                    <div v-if="reportMatches && report.phase === 'copying'" class="small muted">Copied {{ report.copied_frames }}/{{ report.total_frames }} frames</div>
                    <div v-if="reportMatches && report.phase === 'rechecking'" class="small muted">All targets processed. Rechecking the full analyzed range.</div>
                </div>
                <div v-else class="empty-state compact"><span>No worker job for these projects.</span></div>
                <details v-if="latestJob" class="console analysis-console" open><summary>Worker log</summary><pre class="console-output">{{ log || 'Waiting for worker log…' }}</pre></details>
            </section>
        </div>
        <section class="panel">
            <div class="panel-heading"><div><h2>Correction report</h2><p>Local before/after scores and final sequence recheck.</p></div><button class="secondary small-button" @click="loadReport">Refresh report</button></div>
            <div v-if="error" role="alert" class="analysis-alert">{{ error }}</div>
            <div v-if="!reportMatches" class="empty-state"><strong>{{ loading ? 'Loading correction report…' : 'No matching correction report yet' }}</strong><span>Choose the source and baseline used by an existing corrected project, or start a new repair.</span></div>
            <div v-else class="analysis-results">
                <div class="analysis-summary"><span>{{ report.complete ? 'Completed and rechecked' : 'Partial snapshot · ' + report.phase }} · {{ report.processed_targets }}/{{ report.total_targets }} targets</span><span>{{ report.copied_frames }}/{{ report.total_frames }} copied</span></div>
                <div v-if="report.error" class="analysis-alert">{{ report.error }}</div>
                <div class="analysis-metrics">
                    <div><span>Accepted repairs</span><strong class="analysis-pass">{{ report.accepted }}</strong></div>
                    <div><span>Unchanged targets</span><strong>{{ report.unchanged }}</strong></div>
                    <div><span>FLUX calls</span><strong>{{ report.flux_calls }}</strong></div>
                    <div><span>Review pairs before → after</span><strong>{{ report.baseline_review }} → {{ report.final_review ?? '—' }}</strong></div>
                </div>
                <div class="correction-summary">
                    <div class="small muted">Mean score (same analyzed range): <strong>{{ score(report.baseline_mean_score) }} → {{ score(report.final_mean_score) }}</strong> / 100 <span v-if="report.final_uncertain != null"> · {{ report.final_uncertain }} uncertain after recheck</span></div>
                    <div class="correction-actions">
                        <button :disabled="!report.complete || busy" class="secondary small-button" @click="emit('inspect', { input, output })">View recheck</button>
                        <button :disabled="!report.complete || busy" class="primary small-button" @click="play()">Before / After Playback</button>
                    </div>
                </div>
                <div class="analysis-table-wrap">
                    <table class="scene-table analysis-table">
                        <thead><tr><th>Frame</th><th>Method</th><th>Before</th><th>After</th><th>Local status</th><th>Attempts</th></tr></thead>
                        <tbody>
                            <tr v-for="row in report.rows" :key="row.name" :class="{ 'analysis-selected': inspected?.name === row.name }" @click="selectedRow = row.name">
                                <td><button class="text-button" @click="selectedRow = row.name">{{ row.name }}</button></td><td>{{ row.method }}</td><td>{{ score(row.before_score) }}</td><td>{{ score(row.after_score) }}</td><td><span class="status" :class="'quality-' + row.status">{{ row.status }}</span></td><td>{{ row.candidate_attempts }}</td>
                            </tr>
                        </tbody>
                    </table>
                    <div v-if="!report.rows.length" class="empty-state compact">No target processed yet.</div>
                </div>
                <div class="pagination analysis-pagination"><button class="secondary small-button" :disabled="page === 0" @click="page--">Previous</button><span class="small muted">Page {{ page + 1 }} / {{ reportPages }}</span><button class="secondary small-button" :disabled="page + 1 >= reportPages" @click="page++">Next</button></div>
                <div v-if="inspected" class="analysis-inspector correction-inspector">
                    <div class="analysis-inspector-heading"><h3>{{ inspected.name }}</h3><button class="secondary small-button" :disabled="!report.complete || busy" @click="play(inspected)">Play from frame</button></div>
                    <p class="small muted">{{ inspected.note || 'Candidate accepted after neighboring-pair and image-change checks.' }} Local score = worse of the available neighboring pair scores at the time of repair.</p>
                    <div class="comparison analysis-comparison"><figure><figcaption>Before</figcaption><div class="preview"><img :src="api.frame('output', baseline, inspected.name)" alt="Before correction"></div></figure><figure><figcaption>After</figcaption><div class="preview"><img :src="api.frame('output', output, inspected.name)" alt="After correction"></div></figure></div>
                </div>
            </div>
        </section>
        <section v-if="playback && reportMatches && report.complete" class="panel">
            <div class="panel-heading"><div><h2>Before / After Playback</h2><p>Matched frames, synchronized playback at 24 FPS. No MP4 encoding.</p></div><button class="secondary small-button" @click="playback = false">Close player</button></div>
            <FrameSequencePlayer :source-project="input" :input-project="baseline" :output-project="output" input-kind="output"
                first-label="Before" second-label="After" :revision="revision" :initial-frame="initialFrame" />
        </section>
    </div>
</template>
