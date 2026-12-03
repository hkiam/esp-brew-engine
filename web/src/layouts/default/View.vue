<script lang="ts" setup>
/*
 * App-Rahmen.
 *  - Desktop: feste Seitenleiste (einklappbar), Kopfzeile mit Live-Status.
 *  - Handy:   Kopfzeile mit Seitentitel und Live-Status, Navigation unten (Daumenreichweite).
 *  - überall: Verbindungsbanner, fällige Hinweise als Dialog mit Ton/Sprache/Vibration.
 */
import { alertUser, installAudioUnlock } from "@/helpers/alerts";
import { navGroups } from "@/helpers/navigation";
import { connectionOk, lastContact } from "@/helpers/webConn";
import { useAppStore } from "@/store/app";
import { useClientStore } from "@/store/client";
import { useLiveStore } from "@/store/live";
import { mdiAlertOctagon, mdiBellRing, mdiDotsHorizontal, mdiFire, mdiFullscreen, mdiFullscreenExit, mdiImport, mdiMenuOpen, mdiReceiptTextClock, mdiWifiOff } from "@mdi/js";
import { computed, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
import { useRoute } from "vue-router";
import { useDisplay } from "vuetify";

const { t, te } = useI18n({ useScope: "global" });
const route = useRoute();
const { mdAndUp } = useDisplay();
const live = useLiveStore();
const appStore = useAppStore();
const clientStore = useClientStore();

const rail = ref(false);
const version = ref<string>(import.meta.env.VITE_APP_VERSION);
if (import.meta.env.MODE === "development") {
  version.value = `${import.meta.env.VITE_APP_VERSION}-dev`;
}

const pageTitle = computed(() => {
  const key = route.meta?.title as string | undefined;
  return key ? t(key) : "ESP Brew Engine";
});
const isWide = computed(() => route.meta?.wide === true);

const lastContactText = computed(() => (lastContact.value == null ? "–" : new Date(lastContact.value).toLocaleTimeString()));

// ------------------------------------------------------------------ Live-Status in der Kopfzeile
const toneColor = computed(() => (live.tone === "idle" ? "medium-emphasis" : live.tone));
const statusText = computed(() => {
  if (live.fault) {
    return t("control.status_fault");
  }
  if (live.sensorFault) {
    return t("control.sensor_short");
  }
  if (live.paused) {
    return t("control.pause");
  }
  const key = `control.status_${(live.status ?? "").toLowerCase()}`;
  return te(key) ? t(key) : live.status;
});
const tempText = computed(() => (live.temperature == null ? "–" : `${live.temperature.toFixed(1)}${appStore.tempUnit}`));

// ------------------------------------------------------------------ Hinweise
const noteDialog = ref(false);
const noteTitle = ref("");
const noteText = ref("");

watch(
  () => live.dueNotification?.seq,
  () => {
    const n = live.dueNotification;
    if (n == null) {
      return;
    }
    noteTitle.value = n.name;
    noteText.value = n.message;
    noteDialog.value = true;
    alertUser(n.message || n.name, clientStore.clientSettings);
  },
);

// Schutzabschaltung / Fühlerausfall im Lauf: auf jeder Seite melden (Ton, Vibration, Dialog)
const alarmOpen = ref(false);
const alarmText = ref("");
const raiseAlarm = (text: string) => {
  alarmText.value = text;
  alarmOpen.value = true;
  alertUser(text, { ...clientStore.clientSettings, beepEnabled: true });
};
watch(
  () => live.fault,
  (f, old) => {
    if (f && f !== old) {
      raiseAlarm(t("control.alarm_fault"));
    }
  },
);
watch(
  () => live.sensorFault && live.running,
  (bad, old) => {
    if (bad && !old) {
      raiseAlarm(t("control.sensor_fault_running"));
    }
  },
);

// ------------------------------------------------------------------ Vollbild
const fullscreen = ref(false);
const toggleFullscreen = () => {
  if (document.fullscreenElement) {
    document.exitFullscreen();
  } else {
    document.documentElement.requestFullscreen({ navigationUI: "hide" }).catch(() => undefined);
  }
};
document.addEventListener("fullscreenchange", () => {
  fullscreen.value = document.fullscreenElement != null;
});

// untere Navigation: "Mehr" ist aktiv für alle Seiten außerhalb der drei Hauptziele
const bottomNav = computed(() => {
  const p = route.path.toLowerCase();
  if (p === "/" || p.startsWith("/control")) {
    return "control";
  }
  if (p.startsWith("/mashschedules")) {
    return "schedules";
  }
  if (p.startsWith("/import")) {
    return "import";
  }
  return "more";
});

onMounted(() => installAudioUnlock());
</script>

<template>
  <v-app>
    <!-- Seitenleiste (Desktop) -->
    <v-navigation-drawer v-if="mdAndUp" permanent :rail="rail" width="260" class="be-drawer">
      <div class="d-flex align-center px-4 py-4 brand" :class="{ 'justify-center px-0': rail }">
        <v-avatar color="primary" size="34" rounded="lg">
          <v-icon :icon="mdiFire" color="black" size="20" />
        </v-avatar>
        <div v-if="!rail" class="ml-3">
          <div class="font-weight-bold" style="line-height: 1.1">Brew Engine</div>
          <div class="text-caption text-medium-emphasis">v{{ version }}</div>
        </div>
      </div>

      <v-list nav density="comfortable" class="pt-0">
        <template v-for="group in navGroups" :key="group.title">
          <v-list-subheader v-if="!rail">{{ t(group.title) }}</v-list-subheader>
          <v-divider v-else class="my-2" />
          <v-list-item
            v-for="item in group.items"
            :key="item.to"
            :to="item.to"
            :prepend-icon="item.icon"
            :title="t(item.title)"
            rounded="lg"
            color="primary"
            :active="item.to === '/control' ? bottomNav === 'control' : undefined" />
        </template>
      </v-list>

      <template v-slot:append>
        <div class="pa-2">
          <v-btn block variant="text" :icon="rail" @click="rail = !rail" :aria-label="t('general.collapse')">
            <v-icon :icon="mdiMenuOpen" :style="rail ? 'transform: scaleX(-1)' : ''" />
            <span v-if="!rail" class="ml-2">{{ t("general.collapse") }}</span>
          </v-btn>
        </div>
      </template>
    </v-navigation-drawer>

    <!-- Kopfzeile -->
    <v-app-bar flat density="comfortable" class="be-appbar">
      <v-app-bar-title>
        <span class="font-weight-bold">{{ pageTitle }}</span>
      </v-app-bar-title>

      <template v-slot:append>
        <!-- Live-Status: Punkt + Temperatur + Zustand, Klick führt zur Steuerung -->
        <v-chip
          :to="bottomNav === 'control' ? undefined : '/control'"
          :color="toneColor"
          variant="tonal"
          class="mr-2 status-chip"
          size="default">
          <span class="dot mr-2" :class="{ pulse: live.running && !live.paused }" />
          <span class="tabular font-weight-bold">{{ tempText }}</span>
          <span class="ml-2 d-none d-sm-inline">{{ statusText }}</span>
        </v-chip>
        <v-btn v-if="mdAndUp" icon variant="text" @click="toggleFullscreen" :aria-label="t('general.fullscreen')">
          <v-icon :icon="fullscreen ? mdiFullscreenExit : mdiFullscreen" />
        </v-btn>
      </template>
    </v-app-bar>

    <v-main>
      <v-slide-y-transition>
        <div v-if="!connectionOk" class="conn-banner d-flex align-center px-4 py-2">
          <v-icon :icon="mdiWifiOff" size="18" class="mr-2" />
          <span class="text-body-2">{{ t("general.connection_lost", { time: lastContactText }) }}</span>
        </div>
      </v-slide-y-transition>

      <div :class="isWide ? 'page-wide' : 'page'">
        <router-view v-slot="{ Component }">
          <keep-alive include="Control">
            <component :is="Component" />
          </keep-alive>
        </router-view>
      </div>
    </v-main>

    <!-- Navigation unten (Handy) -->
    <v-bottom-navigation v-if="!mdAndUp" :model-value="bottomNav" grow color="primary" class="be-bottomnav" height="64">
      <v-btn value="control" to="/control">
        <v-icon :icon="mdiFire" />
        <span>{{ t("links.brew_short") }}</span>
      </v-btn>
      <v-btn value="schedules" to="/mashschedules">
        <v-icon :icon="mdiReceiptTextClock" />
        <span>{{ t("links.schedules_short") }}</span>
      </v-btn>
      <v-btn value="import" to="/import">
        <v-icon :icon="mdiImport" />
        <span>{{ t("links.import") }}</span>
      </v-btn>
      <v-btn value="more" to="/more">
        <v-icon :icon="mdiDotsHorizontal" />
        <span>{{ t("links.more") }}</span>
      </v-btn>
    </v-bottom-navigation>

    <!-- Alarm (auf jeder Seite) -->
    <v-dialog v-model="alarmOpen" max-width="460" persistent>
      <v-card class="pa-2 alarm-card">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="error"><v-icon :icon="mdiAlertOctagon" /></v-avatar>
          </template>
          <v-card-title class="text-h6">{{ t("control.fault_title") }}</v-card-title>
        </v-card-item>
        <v-card-text class="text-body-1">{{ alarmText }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" size="large" to="/control" @click="alarmOpen = false">{{ t("links.control") }}</v-btn>
          <v-btn color="error" variant="flat" size="large" @click="alarmOpen = false">{{ t("general.ok") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- fälliger Hinweis (auf jeder Seite) -->
    <v-dialog v-model="noteDialog" max-width="460">
      <v-card class="pa-2">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="primary" variant="tonal"><v-icon :icon="mdiBellRing" /></v-avatar>
          </template>
          <v-card-title class="text-h6">{{ noteTitle }}</v-card-title>
          <v-card-subtitle>{{ t("control.notification_due") }}</v-card-subtitle>
        </v-card-item>
        <v-card-text v-if="noteText" class="text-body-1" style="white-space: pre-line">{{ noteText }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn color="primary" variant="flat" size="large" @click="noteDialog = false">{{ t("general.done") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>
  </v-app>
</template>

<style scoped>
.be-appbar {
  background: rgba(var(--v-theme-background), 0.85) !important;
  backdrop-filter: saturate(1.4) blur(10px);
  border-bottom: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
}
.be-drawer {
  background: rgb(var(--v-theme-surface)) !important;
}
.be-bottomnav {
  border-top: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  padding-bottom: env(safe-area-inset-bottom);
}
.status-chip {
  font-size: 0.95rem;
}
.alarm-card {
  border-color: rgb(var(--v-theme-error)) !important;
  border-width: 2px !important;
}
.conn-banner {
  background: rgb(var(--v-theme-error));
  color: rgb(var(--v-theme-on-error));
}
.page-wide {
  padding: 12px;
  max-width: 1600px;
  margin: 0 auto;
}
@media (min-width: 960px) {
  .page-wide {
    padding: 20px 24px 40px;
  }
}
</style>
