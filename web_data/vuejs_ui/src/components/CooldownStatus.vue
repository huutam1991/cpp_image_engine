<script setup>
import { computed, onUnmounted, ref, shallowRef, watch } from 'vue'
import { cooldownReading, synchronizeCooldown } from '../cooldownClock.js'

const props = defineProps({ job: Object })
const clock = shallowRef(null)
const now = ref(performance.now())
let timer = null

function stopTimer()
{
    if (timer !== null)
    {
        clearInterval(timer)
        timer = null
    }
}

watch(() => props.job, job =>
{
    now.value = performance.now()
    clock.value = synchronizeCooldown(job, clock.value, now.value)
    if (clock.value && timer === null)
    {
        // Interpolate locally between API polls; no extra network requests.
        timer = setInterval(() => { now.value = performance.now() }, 200)
    }
    else if (!clock.value)
    {
        stopTimer()
    }
}, { immediate: true })

onUnmounted(stopTimer)
const reading = computed(() => cooldownReading(clock.value, now.value))
const ringProgress = computed(() => `${(reading.value.fraction ?? 0) * 100}%`)
</script>

<template>
    <div v-if="clock" class="cooldown-status">
        <div class="cooldown-dial" :class="{ 'dial-unknown': reading.fraction === null }"
            :style="{ '--remaining': ringProgress }">
            <div class="dial-face" role="timer" aria-label="Cooling time remaining" aria-live="off">
                <strong class="dial-time" :class="{ 'long-time': reading.time.length > 5 }">{{ reading.time }}</strong>
                <span class="dial-caption">remaining</span>
            </div>
        </div>
        <div class="cooldown-copy">
            <div class="cooldown-heading" role="status">
                <span class="cooldown-dot" aria-hidden="true"></span>
                <strong>{{ reading.seconds > 0 ? 'Cooling down' : 'Resuming…' }}</strong>
            </div>
            <p>{{ reading.seconds > 0 ? 'Generation resumes automatically when the timer ends.' : 'Waiting for the worker to resume.' }}</p>
            <span class="cooldown-note">Cancel remains available.</span>
        </div>
    </div>
</template>

<style scoped>
.cooldown-status {
    --clock-accent: #99dfcf;
    display: grid;
    grid-template-columns: 120px minmax(0, 1fr);
    align-items: center;
    gap: 18px;
    padding: 16px;
    margin: 12px 0;
    border-radius: 10px;
    border: 1px solid #35545a;
    background: linear-gradient(120deg, #1c3032, #18242c 72%);
}
.cooldown-dial {
    width: 120px;
    aspect-ratio: 1;
    display: grid;
    place-items: center;
    border-radius: 50%;
    padding: 5px;
    background: conic-gradient(var(--clock-accent) 0 var(--remaining), #32454c var(--remaining) 100%);
}
.cooldown-dial.dial-unknown { background: #42625f; }
.dial-face {
    width: 100%;
    height: 100%;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: 3px;
    border-radius: 50%;
    background: #18272d;
    box-shadow: inset 0 0 0 1px #2c3c44;
}
.dial-time {
    color: #e9fbf5;
    font-size: 29px;
    font-weight: 650;
    line-height: 1.15;
    letter-spacing: -.035em;
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
}
.dial-time.long-time { font-size: 20px; }
.dial-caption { color: #94aaa9; font-size: 10px; }
.cooldown-copy { min-width: 0; display: flex; flex-direction: column; gap: 8px; }
.cooldown-heading { display: flex; align-items: center; gap: 8px; color: var(--clock-accent); font-size: 14px; }
.cooldown-dot { width: 7px; height: 7px; flex: 0 0 7px; border-radius: 50%; background: var(--clock-accent); }
.cooldown-copy p { color: #c4d2d7; font-size: 12px; line-height: 1.5; margin: 0; }
.cooldown-note { color: #94aaa9; font-size: 11px; line-height: 1.35; }
@media (max-width: 500px) {
    .cooldown-status { grid-template-columns: 100px minmax(0, 1fr); padding: 12px; gap: 12px; }
    .cooldown-dial { width: 100px; padding: 4px; }
    .dial-time { font-size: 25px; }
    .dial-time.long-time { font-size: 17px; }
}
</style>
