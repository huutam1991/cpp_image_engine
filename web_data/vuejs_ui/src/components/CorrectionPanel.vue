<script setup>
import {computed,onMounted,onUnmounted,ref,watch} from 'vue'
import {api} from '../api.js'
const props=defineProps({workspace:{type:Object,required:true},connected:Boolean,jobs:{type:Array,default:()=>[]},submitting:Boolean})
const emit=defineEmits(['submit'])
const input=ref(''),output=ref(''),selected=ref('all'),flux=ref(false),gain=ref(0.5),edge=ref(640)
const frames=ref([]),report=ref(null),correction=ref(null),error=ref(''),playing=ref(false),position=ref(0)
let timer=null,poll=null
const stabilized=computed(()=>output.value+'_stabilized')
const radius=ref(3),strength=ref(0.85),showStabilized=ref(false),stabilization=ref(null)
const stabilizeJob=computed(()=>props.jobs.find(j=>j.stage==='stabilize'&&j.output===output.value))
const stabilizeBusy=computed(()=>stabilizeJob.value&&['queued','running','cancelling'].includes(stabilizeJob.value.state))
const stabilizedExists=computed(()=>props.workspace.output_projects.includes(stabilized.value))
function stabilize(){error.value='';emit('submit',{stage:'stabilize',project:input.value,output:output.value,analysis_edge:Number(edge.value),smoothing_radius:Number(radius.value),stabilization_strength:Number(strength.value)})}
const corrected=computed(()=>output.value+'_corrected')
const job=computed(()=>props.jobs.find(j=>j.stage==='correct'&&j.project===input.value&&j.output===output.value))
const busy=computed(()=>job.value&&['queued','running','cancelling'].includes(job.value.state))
const current=computed(()=>frames.value[position.value])
const selectedRows=computed(()=>report.value?.rows?.filter(r=>r.status==='review')||[])
const accepted=computed(()=>correction.value?.results?.filter(r=>r.status==='accepted').length||0)
watch(()=>props.workspace.input_projects,list=>{if(!list.includes(input.value))input.value=list[0]||''},{immediate:true})
watch([input,()=>props.workspace.output_projects],([src,list])=>{if(!list.includes(output.value))output.value=list.includes(src)?src:(list.find(x=>!x.endsWith('_corrected'))||'')},{immediate:true})
async function refresh(){if(!input.value||!output.value)return
 try{
  const [r,f]=await Promise.all([api.consistency(input.value,output.value,0,200,'review'),api.frames('output',output.value,0,200)])
  report.value=r;frames.value=f.items.map(x=>x.name);if(position.value>=frames.value.length)position.value=0
 }catch(e){error.value=e.message}
 try{correction.value=await api.correctionReport(corrected.value)}catch{correction.value=null}
 try{stabilization.value=await api.stabilizationReport(stabilized.value)}catch{stabilization.value=null}
}
watch([input,output],()=>{selected.value='all';correction.value=null;report.value=null;frames.value=[];refresh()},{immediate:true})
onMounted(()=>{poll=setInterval(refresh,4000)})
onUnmounted(()=>{clearInterval(poll);clearInterval(timer)})
watch(playing,yes=>{clearInterval(timer);if(yes)timer=setInterval(()=>{if(frames.value.length)position.value=(position.value+1)%frames.value.length},1000/24)})
function submit(){error.value='';emit('submit',{stage:'correct',project:input.value,output:output.value,selected_frame:selected.value,flux_fallback:flux.value,analysis_edge:Number(edge.value),min_gain:Number(gain.value)})}
function recheck(){emit('submit',{stage:'consistency',project:input.value,output:(showStabilized.value?stabilized.value:corrected.value),max_pairs:0,analysis_edge:Number(edge.value),min_score:report.value?.threshold||80,save_diagnostics:true})}
const correctedExists=computed(()=>props.workspace.output_projects.includes(corrected.value))
</script>
<template>
<div class="correction-layout">
<section class="panel">
 <div class="panel-heading"><div><h2>Frame correction engine</h2><p>Motion compensation → optional FLUX regeneration → neighbor quality gate.</p></div><span class="status" v-if="job" :class="job.state">{{job.state}}</span></div>
 <div class="form-row"><label>Original source<select v-model="input"><option v-for="p in workspace.input_projects" :key="p">{{p}}</option></select></label><label>Generated frames<select v-model="output"><option v-for="p in workspace.output_projects.filter(p=>!p.endsWith('_corrected'))" :key="p">{{p}}</option></select></label></div>
 <div class="form-row"><label>Review frame<select v-model="selected"><option value="all">All Review frames</option><option v-for="r in selectedRows" :key="r.name" :value="r.name">{{r.name}} ({{r.score?.toFixed(1)??'uncertain'}})</option></select></label><label>Minimum score improvement<input v-model.number="gain" type="number" min="0" max="100" step="0.1"></label><label>Analysis edge<input v-model.number="edge" type="number" min="160" max="1280"></label></div>
 <label class="analysis-check"><input type="checkbox" v-model="flux"> Enable FLUX regeneration when motion compensation fails (slow)</label>
 <div class="form-footer"><span class="small muted">{{selectedRows.length}} Review transitions · corrected output: {{corrected}}</span><button class="primary" :disabled="!connected||submitting||busy||!report?.complete" @click="submit">{{selected==='all'?'Auto Fix All':'Fix Selected Frame'}}</button><button class="secondary" :disabled="!(showStabilized?stabilizedExists:correctedExists)||submitting" @click="recheck">Recheck Consistency</button></div>
 <p v-if="error" class="analysis-alert">{{error}}</p><p v-if="correction" class="small muted">Correction: {{correction.processed}}/{{correction.total}} attempted · {{accepted}} accepted. Rejected candidates leave the original frame unchanged.</p>
 <div v-if="correction" class="analysis-table-wrap"><table class="scene-table"><thead><tr><th>Frame</th><th>Status</th><th>Method</th><th>Before</th><th>After</th><th>Details</th></tr></thead><tbody><tr v-for="r in correction.results" :key="r.frame"><td>{{r.frame}}</td><td>{{r.status}}</td><td>{{r.method}}</td><td>{{r.before?.toFixed(1)??'—'}}</td><td>{{r.after?.toFixed(1)??'—'}}</td><td>{{r.reason||r.flux_error||''}}</td></tr></tbody></table></div>
</section>
<section class="panel"><div class="panel-heading"><div><h2>Before / after playback</h2><p>Both sequences share one 24 FPS clock. No MP4 export.</p></div><span>{{position+1}} / {{frames.length}}</span></div>
 <div class="correction-players"><div><strong>Original</strong><img v-if="current" :src="api.frame('output',output,current)" alt="Original frame"></div><div><strong>After</strong><label class="small"><input type="checkbox" v-model="showStabilized"> Show stabilized instead of corrected</label><img v-if="current&&(showStabilized?stabilizedExists:correctedExists)" :src="api.frame('output',showStabilized?stabilized:corrected,current)" alt="Corrected frame"><p v-else>Run correction or stabilization to create this sequence.</p></div></div>
 <div class="form-footer"><button class="secondary" @click="playing=!playing" :disabled="!frames.length">{{playing?'Pause':'Play 24 FPS'}}</button><input type="range" min="0" :max="Math.max(0,frames.length-1)" v-model.number="position" style="flex:1"><button class="secondary" @click="refresh">Refresh</button></div>
</section></div>
</template>
<style scoped>.correction-layout{display:grid;gap:18px}.correction-players{display:grid;grid-template-columns:1fr 1fr;gap:16px}.correction-players img{width:100%;aspect-ratio:16/9;object-fit:contain;background:#111;border-radius:8px}.correction-players strong{display:block;margin-bottom:8px}@media(max-width:700px){.correction-players{grid-template-columns:1fr}}</style>
