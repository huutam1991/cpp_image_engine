<script setup>
import PropagationPanel from './PropagationPanel.vue'
defineOptions({ inheritAttrs: false })
</script>

<template>
    <PropagationPanel adaptive v-bind="$attrs" />
</template>
