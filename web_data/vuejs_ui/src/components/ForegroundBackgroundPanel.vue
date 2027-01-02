<script setup>
import PropagationPanel from './PropagationPanel.vue'
defineOptions({ inheritAttrs: false })
</script>

<template>
    <PropagationPanel adaptive segmentation v-bind="$attrs" />
</template>
