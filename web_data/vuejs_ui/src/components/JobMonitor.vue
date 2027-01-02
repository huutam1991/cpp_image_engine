<script setup>
import { computed, nextTick, ref, watch } from 'vue'
import { activeState, progress, stageName } from '../workflow.js'
import CooldownStatus from './CooldownStatus.vue'

const props = defineProps({
    jobs: { type: Array, required: true },
    selectedId: Number,
    detail: Object,
    cancelling: Boolean,
    connected: Boolean,
})
const emit = defineEmits(['select', 'cancel'])
const consoleBox = ref(null)
const selected = computed(() => props.jobs.find((job) => job.id === props.selectedId))
const log = computed(() => props.detail && props.detail.id === props.selectedId
    ? (props.detail.log || '').replace(/\r\n/g, '\n').replace(/\r/g, '\n')
    : '')

watch(log, async () =>
{
    const box = consoleBox.value
    const nearEnd = !box || box.scrollHeight - box.scrollTop - box.clientHeight < 80
    await nextTick()
    if (nearEnd && consoleBox.value)
    {
        consoleBox.value.scrollTop = consoleBox.value.scrollHeight
    }
})
</script>

<template>
    <section class="panel monitor-panel">
        <div class="panel-heading">
            <div><h2>Job monitor</h2><p>Queue and engine output</p></div>
            <span class="small muted">{{ jobs.filter(j => activeState(j.state)).length }} active</span>
        </div>

        <div v-if="!jobs.length" class="empty-state compact">
            <strong>No jobs yet</strong><span>Run a pipeline step to see it here.</span>
        </div>
        <div v-else class="job-list">
            <button v-for="job in jobs" :key="job.id" class="job-row"
                :class="{ 'job-selected': job.id === selectedId }" @click="emit('select', job.id)">
                <span class="job-name">
                    <strong>{{ stageName(job.stage) }}</strong>
                    <span class="small muted">#{{ job.id }}<template v-if="job.project || job.video"> · {{ job.project || job.video }}</template></span>
                </span>
                <span class="status" :class="job.state">{{ job.cooldown_remaining_seconds > 0 ? 'cooling' : job.state }}</span>
            </button>
        </div>

        <div v-if="selected" class="job-detail">
            <div class="progress-heading">
                <span>{{ stageName(selected.stage) }} <span class="muted">#{{ selected.id }}</span></span>
                <strong v-if="progress(selected) !== null">{{ progress(selected) }}%</strong>
                <span v-else class="small muted">{{ selected.state === 'running' ? 'Processing…' : selected.state }}</span>
            </div>
            <div class="progress-track" role="progressbar" aria-label="Job progress"
                :aria-valuenow="progress(selected) ?? undefined">
                <div :class="{ indeterminate: progress(selected) === null && selected.state === 'running' }"
                    :style="{ width: (progress(selected) ?? 0) + '%' }"></div>
            </div>
            <CooldownStatus :job="selected" />
            <div class="job-footer">
                <span class="small muted">
                    <template v-if="selected.progress_total">{{ selected.progress_current }} / {{ selected.progress_total }} frames</template>
                    <template v-else-if="selected.exit_code !== null && selected.exit_code !== undefined">Exit code: {{ selected.exit_code }}</template>
                    <template v-else>Sequential worker</template>
                </span>
                <button v-if="activeState(selected.state) && selected.state !== 'cancelling'" class="danger small-button"
                    :disabled="cancelling || !connected" @click="emit('cancel', selected.id)">{{ cancelling ? 'Cancelling…' : 'Cancel job' }}</button>
            </div>
        </div>

        <div class="console">
            <div class="console-header"><span><span class="terminal-symbol">&gt;_</span> Engine log</span><span class="small muted">{{ selectedId ? '#' + selectedId : '—' }}</span></div>
            <pre ref="consoleBox" class="console-output">{{ log || (selected ? 'Waiting for engine output…' : 'No job selected.') }}</pre>
        </div>
    </section>
</template>
