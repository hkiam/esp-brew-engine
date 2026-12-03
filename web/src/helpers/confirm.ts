/*
 * Globale Rückfrage (Dialog im Layout). Rückgabe true = bestätigt.
 * Damit nennen Stop, Überspringen, Quittieren, Verwerfen … überall dieselben, klaren Folgen.
 */
import { ref } from "vue";

export interface IConfirmRequest {
  title: string;
  text: string;
  action: string;
  color?: string;
  cancel?: string;
}
interface IPendingConfirm extends IConfirmRequest {
  resolve: (ok: boolean) => void;
}

export const pendingConfirm = ref<IPendingConfirm | null>(null);

export const askConfirm = (req: IConfirmRequest): Promise<boolean> =>
  new Promise<boolean>((resolve) => {
    // eine offene Rückfrage wird durch die neue ersetzt (gilt als abgebrochen)
    pendingConfirm.value?.resolve(false);
    pendingConfirm.value = {
      ...req,
      resolve: (ok) => {
        pendingConfirm.value = null;
        resolve(ok);
      },
    };
  });
