<script lang="ts" setup>
/*
 * Einstellungen dieses Geräts (Browser): Ton, Sprache, Design, Bildschirm anlassen.
 * Gespeichert in localStorage, gelten nur hier.
 */
import { audioState, playAlarmPattern, unlockAudio } from "@/helpers/alerts";
import { toast } from "@/helpers/toast";
import { setKeepAwake, wakeState } from "@/helpers/wakeLock";
import type { IClientSettings } from "@/interfaces/IClientSettings";
import type { ITitleValue } from "@/interfaces/ITitleValue";
import { useAppStore } from "@/store/app";
import { useClientStore } from "@/store/client";
import { onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const clientStore = useClientStore();
const appStore = useAppStore();

// Kopie: erst "Speichern" übernimmt
const clientSettings = ref<IClientSettings>({ ...clientStore.clientSettings });

const testMessage = ref<string>(t("clientsettings.test_message"));
const voices = ref<Array<ITitleValue>>([]);

const testVoice = () => {
  if (clientSettings.value.voiceUri == null || !("speechSynthesis" in window)) {
    return;
  }
  const synth = window.speechSynthesis;
  const foundVoice = synth.getVoices().find((v) => v.voiceURI === clientSettings.value.voiceUri);
  if (foundVoice == null) {
    return;
  }
  const ssu = new SpeechSynthesisUtterance(testMessage.value);
  ssu.voice = foundVoice;
  ssu.rate = clientSettings.value.speechRate;
  ssu.volume = clientSettings.value.speechVolume;
  synth.speak(ssu);
};

const testAlarm = () => {
  unlockAudio();
  window.setTimeout(() => {
    if (!playAlarmPattern(Math.max(clientSettings.value.beepVolume, 0.6))) {
      toast(t("audio.locked"), "warning");
    }
  }, 100);
};

const loadVoices = () => {
  if (!("speechSynthesis" in window)) {
    voices.value = [{ title: t("clientsettings.voice_none"), value: null }];
    return;
  }
  voices.value = window.speechSynthesis
    .getVoices()
    .slice()
    .sort((a, b) => a.name.localeCompare(b.name))
    .map((voice) => ({ title: `${voice.name} (${voice.lang})`, value: voice.voiceURI }));
  voices.value.push({ title: t("clientsettings.voice_none"), value: null });
};

onMounted(() => {
  loadVoices();
  // Stimmen werden in manchen Browsern erst verzögert geliefert
  if ("speechSynthesis" in window) {
    window.speechSynthesis.addEventListener?.("voiceschanged", loadVoices);
  }
});
onBeforeUnmount(() => {
  if ("speechSynthesis" in window) {
    window.speechSynthesis.removeEventListener?.("voiceschanged", loadVoices);
  }
});

const save = () => {
  clientStore.clientSettings = { ...clientSettings.value };
  clientStore.saveLocalSettings();
  setKeepAwake(clientSettings.value.keepAwake);
  toast(t("general.saved"));
};
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-alert v-if="appStore.systemSettings != null && !appStore.systemSettings.buzzerPin" type="info" class="mb-4">{{ t("clientsettings.no_buzzer") }}</v-alert>
    <v-alert v-if="audioState === 'suspended'" type="warning" class="mb-4">{{ t("audio.locked") }}</v-alert>
    <v-alert v-if="audioState === 'unavailable'" type="error" class="mb-4">{{ t("audio.unavailable") }}</v-alert>

    <v-form @submit.prevent>
      <div class="section-title">{{ t("clientsettings.sound") }}</div>
      <v-row>
        <v-col cols="12" md="3">
          <v-switch v-model="clientSettings.beepEnabled" :label="t('clientsettings.beep')" />
        </v-col>
        <v-col cols="12" md="9">
          <v-slider v-model="clientSettings.beepVolume" :label="t('clientsettings.beep_volume')" :step="0.05" thumb-label :max="1" :min="0.1" />
        </v-col>
      </v-row>
      <div class="text-caption text-medium-emphasis mb-2">{{ t("clientsettings.alarm_hint") }}</div>
      <v-btn variant="tonal" size="large" class="mb-4" @click="testAlarm">{{ t("clientsettings.test_alarm") }}</v-btn>

      <v-row>
        <v-col cols="12" md="3">
          <v-switch v-model="clientSettings.speechEnabled" :label="t('clientsettings.speech')" />
        </v-col>
        <v-col cols="12" md="9">
          <v-slider v-model="clientSettings.speechVolume" :label="t('clientsettings.speech_volume')" :step="0.05" thumb-label :max="1" :min="0.1" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <v-select v-model="clientSettings.voiceUri" :label="t('clientsettings.voice')" :items="voices" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <v-slider v-model="clientSettings.speechRate" :label="t('clientsettings.speech_rate')" :step="0.05" thumb-label :max="2" :min="0.1" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" sm="9">
          <v-text-field v-model="testMessage" :label="t('clientsettings.test_message')" />
        </v-col>
        <v-col cols="12" sm="3">
          <v-btn color="primary" variant="tonal" size="large" block @click="testVoice">{{ t("clientsettings.test") }}</v-btn>
        </v-col>
      </v-row>

      <div class="section-title">{{ t("links.display") }}</div>
      <v-switch v-model="clientSettings.keepAwake" :label="t('wake.label')" hide-details />
      <div class="text-caption text-medium-emphasis mb-1">{{ t("wake.hint") }}</div>
      <div class="text-body-2 mb-4">{{ t("wake.current") }}: {{ t(`wake.state_${wakeState}`) }}</div>
      <v-switch v-model="clientSettings.darkMode" :label="t('clientsettings.darkMode')" />

      <v-btn color="primary" variant="flat" size="large" class="mt-4" @click="save">{{ t("general.save") }}</v-btn>
    </v-form>
  </v-container>
</template>
