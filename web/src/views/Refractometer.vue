<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { computed, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const ogTypes = ["Brix", "Gravity"];
const ogType = ref("Brix");

const abvCalcMethods = ["Papazian", "Daniels"];
const abvCalcMethod = ref("Daniels");

// Eingaben: gültige Zahl oder null (leer/ungültig) – dann wird kein Ergebnis angezeigt
const ogInput = ref<number | null>(20);
const fgInput = ref<number | null>(12);
const wortCorrectionFactor = ref<number | null>(1);

// Stammwürze: Brix 0–40 oder SG 1,000–1,200 (auch als 1000–1200 eingebbar)
const ogMin = computed(() => (ogType.value === "Brix" ? 0 : 1));
const ogMax = computed(() => (ogType.value === "Brix" ? 40 : 1200));

const convertPlatoToGravity = (plato: number): number => plato / (258.6 - (plato / 258.2) * 227.1) + 1;

const convertGravityToPlato = (gravity: number): number => {
  const plato = -1 * 616.868 + 1111.14 * gravity - 630.272 * gravity ** 2 + 135.997 * gravity ** 3;
  return plato;
};

const convertGravityToBrix = (gravity: number) => ((182.4601 * gravity - 775.6821) * gravity + 1262.7794) * gravity - 669.5622;

const calcFBFromBrix = (startBrix: number, endBrix: number) => {
  const fg = 1.001843 - 0.002318474 * startBrix - 0.000007775 * (startBrix * startBrix) - 0.000000034 * (startBrix * startBrix * startBrix) + 0.00574 * endBrix + 0.00003344 * (endBrix * endBrix) + 0.000000086 * (endBrix * endBrix * endBrix);
  return fg;
};

const calcABVPapazian = (startSG: number, endSG: number) => (startSG - endSG) * 131.25;

const calcABVDaniels = (startSG: number, endSG: number) => ((76.08 * (startSG - endSG)) / (1.775 - startSG)) * (endSG / 0.794);

// SG als 1050 eingegeben -> 1,050
const normalize = (v: number | null): number | null => {
  if (v == null) {
    return null;
  }
  return v > 1000 ? v / 1000 : v;
};

const ogInputCorrected = computed(() => normalize(ogInput.value));
const fgInputCorrected = computed(() => normalize(fgInput.value));

const ogPlato = computed<number | null>(() => {
  const og = ogInputCorrected.value;
  const f = wortCorrectionFactor.value;
  if (og == null || f == null) {
    return null;
  }
  return ogType.value === "Brix" ? og / f : convertGravityToPlato(og);
});

const ogSg = computed<number | null>(() => {
  const og = ogInputCorrected.value;
  const f = wortCorrectionFactor.value;
  if (og == null || f == null) {
    return null;
  }
  return ogType.value === "Brix" ? convertPlatoToGravity(og / f) : og;
});

const ogBrix = computed<number | null>(() => {
  const og = ogInputCorrected.value;
  if (og == null) {
    return null;
  }
  return ogType.value === "Brix" ? og : convertGravityToBrix(og);
});

const fgPlato = computed<number | null>(() => {
  const fg = fgInputCorrected.value;
  const f = wortCorrectionFactor.value;
  if (fg == null || f == null) {
    return null;
  }
  return fg / f;
});

const fgSG = computed<number | null>(() => {
  const brix = ogBrix.value;
  const fg = fgInput.value;
  if (brix == null || fg == null) {
    return null;
  }
  return calcFBFromBrix(brix, fg);
});

const abv = computed<number | null>(() => {
  const og = ogSg.value;
  const fg = fgSG.value;
  if (og == null || fg == null) {
    return null;
  }
  return abvCalcMethod.value === "Papazian" ? calcABVPapazian(og, fg) : calcABVDaniels(og, fg);
});

// Anzeige: "–" statt NaN, wenn eine Eingabe fehlt
const show = (v: number | null, decimals: number): string => (v == null || !Number.isFinite(v) ? "–" : v.toFixed(decimals));

const ogPlatoText = computed(() => show(ogPlato.value, 1));
const ogSgText = computed(() => show(ogSg.value, 3));
const fgPlatoText = computed(() => show(fgPlato.value, 1));
const fgSgText = computed(() => show(fgSG.value, 3));
const abvText = computed(() => show(abv.value, 2));
const abvPrimedText = computed(() => show(abv.value == null ? null : abv.value + 0.3, 2));
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-form @submit.prevent>
      <v-row>
        <v-col cols="12" md="3">
          <!-- key: bei Wechsel Brix/SG neu aufbauen, damit die Bereichsprüfung zur Einheit passt -->
          <NumberField :key="ogType" v-model="ogInput" :min="ogMin" :max="ogMax" :decimals="3" :label='t("refractometer.original_gravity")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-select v-model="ogType" :items="ogTypes" :label='t("refractometer.select")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field :model-value="ogPlatoText" readonly :label='t("refractometer.original_gravity_plato")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field :model-value="ogSgText" readonly :label='t("refractometer.original_gravity_sg")' />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <NumberField v-model="wortCorrectionFactor" :min="0.8" :max="1.2" :decimals="3" :label='t("refractometer.wortCorrectionFactor")' />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <NumberField v-model="fgInput" :min="0" :max="40" :decimals="2" :label='t("refractometer.final_gravity_brix")' />
        </v-col>

        <v-col cols="12" md="3" />

        <v-col cols="12" md="3">
          <v-text-field :model-value="fgPlatoText" readonly :label='t("refractometer.final_gravity_plato")' />
        </v-col>

        <v-col cols="12" md="3">
          <v-text-field :model-value="fgSgText" readonly :label='t("refractometer.final_gravity_sg")' />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field :model-value="abvText" readonly :label='t("refractometer.abv")' />
        </v-col>

        <v-col cols="12" md="3">
          <v-select v-model="abvCalcMethod" :items="abvCalcMethods" :label='t("refractometer.method")' />
        </v-col>

      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field :model-value="abvPrimedText" readonly :label='t("refractometer.abv_sugar")' />
        </v-col>
      </v-row>

    </v-form>
  </v-container>
</template>
