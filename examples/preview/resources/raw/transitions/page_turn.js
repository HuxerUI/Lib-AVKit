export function onTransition(ctx) {
  const { progress } = ctx.transition
  return { progress: ctx.math.smoothstep(0, 1, progress) }
}
