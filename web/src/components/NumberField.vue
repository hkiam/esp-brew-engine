<script lang="ts" setup>
/*
 * Zahlenfeld ohne die Fallen von type="number" + v-model.number:
 *  - akzeptiert Komma und Punkt,
 *  - leeres oder ungültiges Feld ergibt null (nie 0) und wird als Fehler markiert,
 *  - Bereichsprüfung (min/max, optional min ausgeschlossen, ganzzahlig).
 * Der Aufrufer bekommt über v-model immer eine gültige Zahl oder null und darf bei null nichts senden.
 * Weitere Attribute (label, suffix, hint, density …) gehen an v-text-field.
 */
import { formatNumberInput, inRange, parseDecimal } from "@/helpers/number";
import { computed, ref, watch } from "vue";
import { useI18n } from "vue-i18n";

defineOptions({ inheritAttrs: false });

const props = withDefaults(
  defineProps<{
    min?: number;
    max?: number;
    minExclusive?: boolean;
    integer?: boolean;
    optional?: boolean;
    decimals?: number;
  }>(),
  { min: undefined, max: undefined, minExclusive: false, integer: false, optional: false, decimals: 2 },
);

const model = defineModel<number | null>({ required: true });
const { t } = useI18n({ useScope: "global" });

const text = ref(formatNumberInput(model.value, props.decimals));

// Wert von außen geändert (z. B. ±-Knopf, Laden): Text nachziehen, solange er nicht schon dasselbe bedeutet
watch(model, (v) => {
  // null kommt aus einer ungültigen Eingabe: Text stehen lassen, damit der Fehler sichtbar bleibt
  if (v == null) {
    return;
  }
  if (parseDecimal(text.value) !== v) {
    text.value = formatNumberInput(v, props.decimals);
  }
});

const rule = { min: props.min, max: props.max, minExclusive: props.minExclusive, integer: props.integer };

const errorText = (s: string): string | true => {
  if (s.trim() === "") {
    return props.optional ? true : t("general.required");
  }
  const n = parseDecimal(s);
  if (n == null) {
    return t("general.invalid_number");
  }
  if (props.integer && !Number.isInteger(n)) {
    return t("general.integer_required");
  }
  if (!inRange(n, rule)) {
    if (props.min != null && props.max != null) {
      return props.minExclusive ? t("general.value_range_excl", { min: props.min, max: props.max }) : t("general.value_range", { min: props.min, max: props.max });
    }
    if (props.max != null) {
      return t("general.value_max", { max: props.max });
    }
    return props.minExclusive ? t("general.value_above", { min: props.min }) : t("general.value_min", { min: props.min });
  }
  return true;
};

const rules = computed(() => [(v: string) => errorText(String(v ?? ""))]);

const onInput = (v: string) => {
  text.value = v;
  const n = parseDecimal(v);
  model.value = n != null && inRange(n, rule) ? n : null;
};
</script>

<template>
  <v-text-field v-bind="$attrs" :model-value="text" type="text" :inputmode="integer && (min ?? 0) >= 0 ? 'numeric' : 'decimal'" autocomplete="off" :rules="rules" @update:model-value="onInput" />
</template>
