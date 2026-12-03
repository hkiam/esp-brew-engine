<script lang="ts" setup>
// "Mehr" (Handy): alle Einstellungen und Werkzeuge als Liste, dazu Version und Vollbild
import { navGroups } from "@/helpers/navigation";
import { mdiChevronRight, mdiFullscreen, mdiMonitorScreenshot } from "@mdi/js";
import { useI18n } from "vue-i18n";

const { t } = useI18n({ useScope: "global" });
const version = import.meta.env.VITE_APP_VERSION;

// Brauen-Gruppe steckt bereits in der unteren Navigation
const groups = navGroups.filter((g) => g.title !== "links.brewing");

const fullscreen = () => document.documentElement.requestFullscreen({ navigationUI: "hide" }).catch(() => undefined);
</script>

<template>
  <div>
    <template v-for="group in groups" :key="group.title">
      <div class="section-title">{{ t(group.title) }}</div>
      <v-card>
        <v-list lines="two" class="py-0">
          <template v-for="(item, i) in group.items" :key="item.to">
            <v-divider v-if="i > 0" />
            <v-list-item :to="item.to" :title="t(item.title)" :subtitle="item.subtitle ? t(item.subtitle) : undefined">
              <template v-slot:prepend>
                <v-avatar color="primary" variant="tonal" rounded="lg"><v-icon :icon="item.icon" /></v-avatar>
              </template>
              <template v-slot:append><v-icon :icon="mdiChevronRight" class="text-medium-emphasis" /></template>
            </v-list-item>
          </template>
        </v-list>
      </v-card>
    </template>

    <div class="section-title">{{ t("links.display") }}</div>
    <v-card>
      <v-list class="py-0">
        <v-list-item :title="t('kettle.open')" :subtitle="t('kettle.open_sub')" :prepend-icon="mdiMonitorScreenshot" to="/kettle" />
        <v-divider />
        <v-list-item :title="t('general.fullscreen')" :prepend-icon="mdiFullscreen" @click="fullscreen" />
      </v-list>
    </v-card>

    <div class="text-center text-caption text-medium-emphasis mt-8">ESP Brew Engine v{{ version }}</div>
  </div>
</template>
