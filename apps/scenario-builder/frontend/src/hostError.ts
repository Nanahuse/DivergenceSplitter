import type { HostError } from "./model";

export function isStatePublicationError(error: HostError): boolean {
  return error.scope === "state";
}
