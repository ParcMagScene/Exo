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
  'floorplan:0',
];

const MAX_MODE_LENGTH = 32;

/** Construit le message hello envoyé à l'ouverture du WebSocket d'état. */
export function buildHelloMessage(
  topics: readonly string[],
  since: number | null,
  mode?: string | null,
): Record<string, unknown> {
  const hello: Record<string, unknown> = { type: 'hello', topics: [...topics] };
  if (since !== null) hello.since = since;
  const activeMode = mode?.trim() ?? '';
  if (activeMode.length > 0 && activeMode.length <= MAX_MODE_LENGTH) {
    hello.mode = activeMode;
  }
  return hello;
}
