<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { activeState, progress } from '../workflow.js'
import FrameSequencePlayer from './FrameSequencePlayer.vue'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean,
    submitting: Boolean,
    cancelling: Boolean,
    jobs: { type: Array, default: () => [] },
    detail: Object,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'inspect'])
const input = ref('')
const baseline = ref('')
const output = ref('')
const frames = ref(24)
const edge = ref(1024)
const analysis = ref(640)
const coverage = ref(93)
const flux = ref(0)
const prompt = ref('')
const mode = ref('raft_ebsynth')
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

function suggestedName()
{
    const base = (input.value || 'video').slice(0, 145) + (mode.value === 'farneback' ? '_propagated' : '_' + mode.value)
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
    baseline.value = list.includes(value) ? value : ''
    flux.value = baseline.value ? 0 : 1
    output.value = suggestedName()
}, { immediate: true })

watch(baseline, value =>
{
    flux.value = value ? 0 : 1
})
watch(mode, value =>
{
    if (value !== 'farneback' && analysis.value > 768) analysis.value = 640
    output.value = suggestedName()
})

const latestJob = computed(() => props.jobs.find(j => j.stage === 'propagate' && j.output === output.value))
const busy = computed(() => Boolean(latestJob.value && activeState(latestJob.value.state)))
const percentage = computed(() => latestJob.value ? progress(latestJob.value) : null)
const exists = computed(() => props.workspace.output_projects.includes(output.value))
const validName = computed(() => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(output.value))
const validInteger = (v, a, b) => Number.isInteger(v) && v >= a && v <= b
const canRun = computed(() => props.connected && !props.submitting && !busy.value &&
    input.value && validName.value && !exists.value && output.value !== baseline.value &&
    validInteger(frames.value, 0, 50000) && validInteger(edge.value, 128, 2048) && edge.value % 32 === 0 &&
    validInteger(analysis.value, 160, mode.value === 'farneback' ? 1280 : 768) && validInteger(flux.value, 0, 50) &&
    Number.isFinite(coverage.value) && coverage.value >= 0 && coverage.value <= 100)
const pages = computed(() => Math.max(1, Math.ceil((report.value?.row_total || 0) / 25)))
const before = computed(() => compareProject.value || report.value?.input_project || input.value)
const beforeKind = computed(() => compareProject.value ? 'output' : 'input')
const modeName = value => ({ farneback: 'Farneback', raft: 'RAFT-Small', raft_ebsynth: 'RAFT + EbSynth' }[value || 'farneback'] || value)
const percent = v => Number.isFinite(v) ? (v * 100).toFixed(1) + '%' : '—'
const method = v => ({ reused_keyframe: 'Reused anchor', new_keyframe: 'FLUX anchor', propagated: 'Motion warp', ebsynth_repair: 'EbSynth repair' }[v] || v)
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
        const data = await api.propagation(output.value, page.value * 25, 25, controller.signal)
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
watch(() => latestJob.value?.state, load)
watch(() => report.value?.output_project, value =>
{
    if (!value) return
    const old = report.value.input_project + '_propagated'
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
    emit('submit', {
        stage: 'propagate', project: input.value, baseline: baseline.value,
        output: output.value, max_frames: frames.value, long_edge: edge.value,
        analysis_edge: analysis.value, propagation_coverage: coverage.value / 100,
        max_flux_calls: flux.value, prompt: prompt.value, motion_mode: mode.value,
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
    timer = setInterval(load, 2000)
})
onUnmounted(() =>
{
    disposed = true
    clearInterval(timer)
    controller?.abort()
})
</script>

<template>
    <div class="propagation">
        <div class="prop-grid">
            <section class="panel">
                <div class="panel-heading">
                    <div><h2>Scene-anchored generation</h2><p>One FLUX anchor per scene. Source motion drives the remaining frames.</p></div>
                </div>
                <form class="prop-body" @submit.prevent="run">
                    <div class="prop-fields">
                        <label>Original project<select v-model="input" :disabled="busy"><option v-for="name in workspace.input_projects" :key="name">{{ name }}</option></select></label>
                        <label>Reuse FLUX keyframes<select v-model="baseline" :disabled="busy"><option value="">Generate new anchors</option><option v-for="name in workspace.output_projects" :key="name">{{ name }}</option></select></label>
                        <label class="wide">Motion engine
                            <select v-model="mode" :disabled="busy">
                                <option value="farneback">Farneback — classical optical flow</option>
                                <option value="raft">RAFT-Small — learned optical flow</option>
                                <option value="raft_ebsynth">RAFT + EbSynth — selective patch reconstruction</option>
                            </select>
                        </label>
                        <label class="wide">New output project<input v-model.trim="output" :disabled="busy" required /></label>
                        <label>Max frames (0 = all)<input v-model.number="frames" type="number" min="0" max="50000" :disabled="busy" /></label>
                        <label>New anchor long edge<input v-model.number="edge" type="number" min="128" max="2048" step="32" :disabled="busy" /></label>
                        <label>Motion analysis edge<input v-model.number="analysis" type="number" min="160" :max="mode === 'farneback' ? 1280 : 768" :disabled="busy" /></label>
                        <label>Reliable coverage threshold (%)<input v-model.number="coverage" type="number" min="0" max="100" :disabled="busy" /></label>
                        <label>Max new FLUX calls<input v-model.number="flux" type="number" min="0" max="50" :disabled="busy" /></label>
                        <label class="wide">Prompt for new anchors (optional)<textarea v-model="prompt" rows="2" :disabled="busy" placeholder="Default illustration prompt"></textarea></label>
                    </div>
                    <p class="muted small">Requires scenes.csv. Reuse reads only the first frame of each scene and preserves its resolution. Missing anchors require FLUX budget. RAFT runs separately from FLUX. EbSynth reconstructs only risky moving regions; synthesized pixels remain flagged for review.</p>
                    <div class="prop-actions">
                        <button type="button" class="secondary" :disabled="busy" @click="output = suggestedName()">New output name</button>
                        <button class="primary" :disabled="!canRun">Run propagation</button>
                    </div>
                    <p v-if="exists" class="small muted">This output exists. Select another name to run again, or inspect its report below.</p>
                    <label class="small">Load an existing output report
                        <select :value="exists ? output : ''" :disabled="busy" @change="output = $event.target.value || suggestedName()">
                            <option value="">Choose output</option>
                            <option v-for="name in workspace.output_projects" :key="name">{{ name }}</option>
                        </select>
                    </label>
                </form>
            </section>
            <section class="panel">
                <div class="panel-heading"><div><h2>Worker progress</h2><p>Propagation → consistency check</p></div><span v-if="latestJob" class="muted small">{{ latestJob.state }}</span></div>
                <div class="prop-body">
                    <div class="progress-heading"><strong>{{ report?.phase || latestJob?.state || 'Ready' }}</strong><span>{{ report?.processed_frames ?? latestJob?.progress_current ?? 0 }}/{{ report?.total_frames ?? latestJob?.progress_total ?? 0 }} frames</span></div>
                    <div class="progress-track"><div :style="{ width: (percentage ?? (report?.complete ? 100 : 0)) + '%' }"></div></div>
                    <div v-if="report?.phase === 'checking'" class="small muted">All frames saved. Running temporal consistency analysis.</div>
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
                <div><h2>{{ report.output_project }}</h2><p>{{ report.width || '—' }} × {{ report.height || '—' }} · {{ modeName(report.motion_mode) }} · Coverage is a motion-confidence heuristic, not visual accuracy.</p></div>
                <button class="secondary small-button" @click="load">Refresh</button>
            </div>
            <div class="prop-body">
                <div class="prop-metrics">
                    <div class="stat"><span>New FLUX calls</span><strong>{{ report.flux_calls }}</strong></div>
                    <div class="stat"><span>Reused anchors</span><strong>{{ report.reused_keyframes }}</strong></div>
                    <div class="stat"><span>Propagated frames</span><strong>{{ report.propagated_frames }}</strong></div>
                    <div class="stat"><span>Review required</span><strong>{{ report.review }}</strong></div>
                    <div class="stat"><span>RAFT flow pairs</span><strong>{{ report.raft_pair_calls ?? 0 }}</strong></div>
                    <div class="stat"><span>EbSynth repaired frames</span><strong>{{ report.ebsynth_calls ?? 0 }}</strong></div>
                    <div class="stat"><span>Generation time</span><strong>{{ Number.isFinite(report.generation_seconds) ? report.generation_seconds.toFixed(1) + ' s' : '—' }}</strong></div>
                    <div class="stat"><span>EbSynth time</span><strong>{{ Number.isFinite(report.ebsynth_seconds) ? report.ebsynth_seconds.toFixed(1) + ' s' : '—' }}</strong></div>
                </div>
                <p v-if="report.complete" class="small muted">This run avoided {{ report.processed_frames - report.flux_calls }} new FLUX calls versus generating every frame. Reused anchors were generated previously.</p>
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
                    <FrameSequencePlayer :input-project="before" :output-project="report.output_project"
                        :input-kind="beforeKind" :first-label="beforeKind === 'output' ? compareProject : 'Original'"
                        :second-label="modeName(report.motion_mode)" :initial-frame="frame" :revision="revision" />
                </div>
                <div class="analysis-table-wrap">
                    <table class="scene-table analysis-table">
                        <thead><tr><th>Frame</th><th>Anchor</th><th>Method</th><th>Coverage</th><th>Background lock</th><th>History</th><th>EbSynth area</th><th>Status</th></tr></thead>
                        <tbody><tr v-for="row in report.rows" :key="row.name" :class="{ 'analysis-selected': selected?.name === row.name }" @click="frame = row.name">
                            <td>{{ row.frame }}</td><td>{{ row.anchor_frame }}</td><td>{{ method(row.method) }}</td><td>{{ percent(row.coverage) }}</td>
                            <td>{{ percent(row.background_lock) }}</td><td>{{ percent(row.history_coverage) }}</td><td>{{ row.ebsynth_applied ? percent(row.synthesis_fraction) : '—' }}</td><td :class="row.status === 'review' ? 'prop-review' : 'prop-pass'">{{ row.status }}</td>
                        </tr></tbody>
                    </table>
                </div>
                <div class="prop-actions"><button class="secondary" :disabled="page === 0" @click="page--">Previous</button><span class="small muted">{{ page + 1 }} / {{ pages }}</span><button class="secondary" :disabled="page + 1 >= pages" @click="page++">Next</button></div>
                <div v-if="selected" class="prop-preview">
                    <figure><figcaption>Source · {{ selected.name }}</figcaption><img :src="api.frame('input', report.input_project, selected.name)" alt="Original frame" /></figure>
                    <figure><figcaption>Propagated · {{ selected.status }}</figcaption><img :src="api.frame('output', report.output_project, selected.name)" alt="Propagated frame" /></figure>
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
.prop-metrics { display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); gap: 12px; }
.prop-actions { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; justify-content: space-between; }
.prop-log { white-space: pre-wrap; overflow-wrap: anywhere; overflow: auto; max-height: 350px; font-size: 12px; background: #11161d; padding: 12px; border-radius: 6px; }
.prop-preview { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 12px; }
.prop-preview figure { margin: 0; }
.prop-preview img { width: 100%; height: auto; border-radius: 6px; display: block; }
.prop-preview figcaption { font-size: 12px; color: var(--muted); margin-bottom: 8px; }
.prop-pass { color: #92d4bc; }
.prop-review { color: #ecbc91; }
@media (max-width: 1000px) { .prop-grid { grid-template-columns: 1fr; } .prop-metrics { grid-template-columns: repeat(2, 1fr); } }
@media (max-width: 550px) { .prop-fields, .prop-preview { grid-template-columns: 1fr; } }
</style>
