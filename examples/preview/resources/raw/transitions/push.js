export function onTransition(ctx) {
  const { progress } = ctx.transition
  const ease = progress * progress * (3 - 2 * progress)
  const bounce = 0.095 * Math.sin(4 * Math.PI * progress) * Math.sin(Math.PI * progress)
  const seam = Math.max(0, Math.min(1, ease + bounce))
  return {
    progress: seam,
    from: { transform: { translation: { x: seam } } },
    to: { transform: { translation: { x: seam - 1 } } },
  }
}
