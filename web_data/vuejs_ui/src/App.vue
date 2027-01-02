<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue'
import StagePanel from './components/StagePanel.vue'
import JobMonitor from './components/JobMonitor.vue'
import FrameBrowser from './components/FrameBrowser.vue'
import ConsistencyPanel from './components/ConsistencyPanel.vue'
import CorrectionPanel from './components/CorrectionPanel.vue'
import PropagationPanel from './components/PropagationPanel.vue'
import CharacterGeometryPanel from './components/CharacterGeometryPanel.vue'
import ForegroundBackgroundPanel from './components/ForegroundBackgroundPanel.vue'
import AdaptiveKeyframePanel from './components/AdaptiveKeyframePanel.vue'
import LocalRegionCorrectionPanel from './components/LocalRegionCorrectionPanel.vue'
import { api } from './api.js'
import { activeState } from './workflow.js'

const view = ref('pipeline')
const viewInfo = {
    geometry: { breadcrumb: 'Character geometry', title: 'Character Geometry Stabilization', description: 'Correct artificial scale and position drift while preserving reliable background.' },
    segmentation: { breadcrumb: 'Foreground / background', title: 'Foreground/Background Segmentation', description: 'Protect moving silhouettes and stabilize reliable background regions.' },
    local: { breadcrumb: 'Local correction', title: 'Local Region Correction', description: 'Find suspicious regions, approve local repairs and compare before / after.' },
    adaptive: { breadcrumb: 'Adaptive keyframes', title: 'Adaptive Keyframe Generation', description: 'Refresh anchors when motion becomes unreliable, with a strict FLUX budget.' },
    propagation: { breadcrumb: 'Propagation', title: 'Keyframe propagation', description: 'Keep one illustrated scene anchor and transfer motion from the original video.' },
    pipeline: { breadcrumb: 'Pipeline', title: 'Video to animation', description: 'Manage video processing and image generation.' },
    frames: { breadcrumb: 'Frames', title: 'Frame explorer', description: 'Inspect original and generated frames, scene by scene.' },
    consistency: { breadcrumb: 'Consistency', title: 'Temporal consistency', description: 'Inspect motion, quality issues and drift between animated frames.' },
    correction: { breadcrumb: 'Correction', title: 'Frame correction', description: 'Repair flagged frames and compare the corrected sequence with the original animation.' },
}
const correctionPreset = ref(null)
const consistencyPreset = ref(null)
function openCorrection(preset)
{
    correctionPreset.value = preset
    view.value = 'correction'
}
function openConsistency(preset)
{
    consistencyPreset.value = preset
    view.value = 'consistency'
}
const health = ref(null)
const connected = ref(false)
const checked = ref(false)
const workspace = ref({ videos: [], input_projects: [], output_projects: [] })
const jobs = ref([])
const selectedId = ref(null)
const detail = ref(null)
const submitting = ref(false)
const cancelling = ref(false)
const error = ref('')
const notice = ref('')
let timer
let refreshing = false
let disposed = false
let workspaceRequest = 0
let detailRequest = 0
let jobsRequest = 0

const activeJobs = computed(() => jobs.value.filter((j) => activeState(j.state)).length)

async function refreshWorkspace()
{
    const token = ++workspaceRequest

    try
    {
        const data = await api.workspace()
        if (!disposed && token === workspaceRequest) workspace.value = data
    }
    catch (err)
    {
        if (!disposed && token === workspaceRequest) error.value = err.message
    }
}

async function loadDetail(id)
{
    const token = ++detailRequest
    if (id === null) return
    try
    {
        const result = await api.job(id)
        if (!disposed && token === detailRequest && id === selectedId.value)
        {
            detail.value = result
        }
    }
    catch (err)
    {
        if (!disposed && token === detailRequest && id === selectedId.value)
        {
            detail.value = null
            if (err.status !== 404) error.value = err.message
        }
    }
}

function selectJob(id)
{
    if (id !== selectedId.value) detail.value = null
    selectedId.value = id
    loadDetail(id)
}

async function refreshJobs(preferredId = null)
{
    const token = ++jobsRequest
    const data = await api.jobs()
    if (disposed || token !== jobsRequest) return

    jobs.value = data.slice().sort((a, b) => b.id - a.id)

    if (preferredId !== null && jobs.value.some((job) => job.id === preferredId))
    {
        selectedId.value = preferredId
        detail.value = null
    }
    else if (!jobs.value.some((job) => job.id === selectedId.value))
    {
        selectedId.value = jobs.value[0]?.id ?? null
        detail.value = null
    }
    await loadDetail(selectedId.value)
}

async function refresh()
{
    if (refreshing || disposed) return
    refreshing = true

    try
    {
        const status = await api.health()
        if (disposed) return
        health.value = status
        connected.value = status.status === 'ok'

        // Refresh the workspace so newly-created videos and folders become selectable.
        await Promise.all([refreshWorkspace(), refreshJobs()])
    }
    catch (err)
    {
        if (!disposed)
        {
            connected.value = false
            error.value = 'Cannot reach engine: ' + err.message
        }
    }
    finally
    {
        checked.value = true
        refreshing = false
        if (!disposed)
        {
            clearTimeout(timer)
            timer = setTimeout(refresh, 2000)
        }
    }
}

async function submit(body)
{
    submitting.value = true
    error.value = ''
    notice.value = ''
    try
    {
        const result = await api.submit(body)
        notice.value = 'Job #' + result.id + ' added to queue.'
        // A separate request token prevents an older poll from overwriting this list.
        await refreshJobs(result.id)
        refresh()
    }
    catch (err)
    {
        error.value = err.message
    }
    finally
    {
        submitting.value = false
    }
}

async function cancel(id)
{
    if (!window.confirm('Cancel job #' + id + '? Completed files will remain on disk.')) return
    cancelling.value = true
    error.value = ''
    notice.value = ''
    try
    {
        await api.cancel(id)
        notice.value = 'Cancellation requested for job #' + id + '.'
        await refreshJobs()
        refresh()
    }
    catch (err)
    {
        error.value = err.message
    }
    finally
    {
        cancelling.value = false
    }
}

onMounted(refresh)
onUnmounted(() =>
{
    disposed = true
    clearTimeout(timer)
})
</script>

<template>
    <div class="app-shell">
        <aside class="sidebar">
            <div class="brand">
                <div class="brand-icon"><span></span><span></span><span></span></div>
                <div><strong>Image Engine</strong><small>C++ / FLUX</small></div>
            </div>
            <nav aria-label="Dashboard">
                <button :class="{ current: view === 'pipeline' }" @click="view = 'pipeline'"><span class="nav-icon" aria-hidden="true">▤</span> Pipeline</button>
                <button :class="{ current: view === 'frames' }" @click="view = 'frames'"><span class="nav-icon" aria-hidden="true">▧</span> Frame explorer</button>
                <button :class="{ current: view === 'consistency' }" @click="view = 'consistency'"><span class="nav-icon" aria-hidden="true">↝</span> Consistency</button>
                <button :class="{ current: view === 'correction' }" @click="view = 'correction'"><span class="nav-icon" aria-hidden="true">✦</span> Frame correction</button>
                <button :class="{ current: view === 'propagation' }" @click="view = 'propagation'"><span class="nav-icon" aria-hidden="true">⇢</span> Keyframe propagation</button>
                <button :class="{ current: view === 'adaptive' }" @click="view = 'adaptive'"><span class="nav-icon" aria-hidden="true">◇</span> Adaptive keyframes</button>
                <button :class="{ current: view === 'segmentation' }" @click="view = 'segmentation'"><span class="nav-icon" aria-hidden="true">◩</span> Foreground / background</button>
                <button :class="{ current: view === 'geometry' }" @click="view = 'geometry'"><span class="nav-icon" aria-hidden="true">◎</span> Character geometry</button>
                <button :class="{ current: view === 'local' }" @click="view = 'local'"><span class="nav-icon" aria-hidden="true">⌖</span> Local region correction</button>
            </nav>
            <div class="sidebar-bottom">
                <span class="small muted">Workspace</span>
                <code>{{ health?.data_root || '/mnt/d/image_gen' }}</code>
                <div class="sidebar-status"><span class="dot" :class="{ online: connected }"></span>{{ connected ? 'Engine online' : checked ? 'Engine offline' : 'Connecting' }}</div>
            </div>
        </aside>

        <main class="main-content">
            <header class="topbar">
                <div class="breadcrumb">Workspace <span>/</span> {{ viewInfo[view].breadcrumb }}</div>
                <button class="secondary small-button" @click="refresh">Refresh workspace</button>
            </header>

            <div class="content">
                <div class="page-heading">
                    <div>
                        <h1>{{ viewInfo[view].title }}</h1>
                        <p>{{ viewInfo[view].description }}</p>
                    </div>
                    <span class="connection" :class="{ disconnected: !connected }"><span class="dot" :class="{ online: connected }"></span>{{ connected ? 'Connected' : checked ? 'Disconnected' : 'Connecting…' }}</span>
                </div>

                <div v-if="error" class="message error-box" role="alert"><span>{{ error }}</span><button class="text-button" aria-label="Dismiss error" @click="error = ''">×</button></div>
                <div v-if="notice" class="message success-box" role="status"><span>{{ notice }}</span><button class="text-button" aria-label="Dismiss notice" @click="notice = ''">×</button></div>

                <div class="stats">
                    <div class="stat"><span>Input videos</span><strong>{{ workspace.videos.length }}</strong></div>
                    <div class="stat"><span>Frame projects</span><strong>{{ workspace.input_projects.length }}</strong></div>
                    <div class="stat"><span>Generated projects</span><strong>{{ workspace.output_projects.length }}</strong></div>
                    <div class="stat"><span>Active jobs</span><strong :class="{ 'active-count': activeJobs }">{{ activeJobs }}</strong></div>
                </div>

                <div v-show="view === 'pipeline'" class="dashboard-grid">
                    <StagePanel :workspace="workspace" :connected="connected" :submitting="submitting" @submit="submit" />
                    <JobMonitor :jobs="jobs" :selected-id="selectedId ?? undefined" :detail="detail"
                        :connected="connected" :cancelling="cancelling" @select="selectJob" @cancel="cancel" />
                </div>

                <FrameBrowser v-if="view === 'frames'" :workspace="workspace" @refresh="refreshWorkspace" />
                <ConsistencyPanel v-if="view === 'consistency'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    :preset="consistencyPreset" @submit="submit" @select="selectJob" @cancel="cancel" @correct="openCorrection" />
                <PropagationPanel v-if="view === 'propagation'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
                <AdaptiveKeyframePanel v-if="view === 'adaptive'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
                <ForegroundBackgroundPanel v-if="view === 'segmentation'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
                <CharacterGeometryPanel v-if="view === 'geometry'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
                <LocalRegionCorrectionPanel v-if="view === 'local'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
                <CorrectionPanel v-if="view === 'correction'" :workspace="workspace" :connected="connected"
                    :submitting="submitting" :cancelling="cancelling" :jobs="jobs" :detail="detail" :preset="correctionPreset"
                    @submit="submit" @select="selectJob" @cancel="cancel" @inspect="openConsistency" />
            </div>
        </main>
    </div>
</template>
