<script setup>
import { computed } from 'vue'
const props = defineProps({ job: Object })
const remaining = computed(() => Math.max(0, props.job?.cooldown_remaining_seconds || 0))
const time = computed(() =>
{
    const hours = Math.floor(remaining.value / 3600)
    const minutes = Math.floor(remaining.value % 3600 / 60)
    const seconds = remaining.value % 60
    return (hours ? hours + ':' : '') + String(minutes).padStart(2, '0') + ':' + String(seconds).padStart(2, '0')
})
</script>
<template>
    <div v-if="job?.state === 'running' && remaining > 0" class="cooldown-status" role="status">
        <strong>Cooling down · {{ time }}</strong>
        <span class="small">Generation will resume automatically. Cancel remains available.</span>
    </div>
</template>
<style scoped>
.cooldown-status { display:flex; flex-direction:column; gap:5px; border:1px solid #487b89; background:rgba(46,115,134,.12); color:#a5e4ed; border-radius:7px; padding:10px 12px; margin:10px 0; font-variant-numeric:tabular-nums; }
</style>
