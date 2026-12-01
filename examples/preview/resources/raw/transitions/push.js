export function onTransition(ctx) {
  const { progress } = ctx.transition
  const ease = progress * progress * (3 - 2 * progress)
  const bounce = 0.095 * Math.sin(4 * Math.PI * progress) * Math.sin(Math.PI * progress)
  const seam = Math.max(0, Math.min(1, ease + bounce))
  return {
    mode: "wipe",
    angleDegrees: 0,
    progress: seam,
    from: { x: seam, y: 0, width: 1, height: 1 },
    to: { x: seam - 1, y: 0, width: 1, height: 1 },
  }
}
