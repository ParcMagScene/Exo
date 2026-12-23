export const HELLO_TOPICS: readonly string[] = [
  'house',
  'status',
  'commands',
  'ui.layout',
  'scenes',
  'groups',
  'macros',
  'actions',
  'cameras',
  'network',
  'presence',
  'modes',
];

export interface ModeState {
  data?: { mode?: { mode?: string } | null } | null;
}

/** Mode actif connu du magasin d'état, ou null si absent. */
export function activeModeOf(state: ModeState | null | undefined): string | null {
  const raw = state?.data?.mode?.mode;
  if (typeof raw !== 'string') return null;
  const mode = raw.trim();
  return mode.length > 0 ? mode : null;
}

/** Construit le message hello envoyé à l'ouverture du WebSocket d'état. */
export function buildHelloMessage(
  topics: readonly string[],
  since: number | null,
  mode: string | null | undefined,
): Record<string, unknown> {
  const hello: Record<string, unknown> = { type: 'hello', topics: [...topics] };
  if (since !== null) hello.since = since;
  const activeMode = typeof mode === 'string' ? mode.trim() : '';
  if (activeMode.length > 0) hello.mode = activeMode;
  return hello;
}
