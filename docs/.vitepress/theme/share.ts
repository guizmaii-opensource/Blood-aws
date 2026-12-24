// How a share is printed, everywhere on the site.

/**
 * `part` of `whole` as a percentage: "95%", or "95.3%" with `places` 1.
 *
 * "100%" is all of it and "0%" none of it, and nothing else: where a rounded figure would
 * call something complete, or absent, that is neither, the share gets a decimal ("99.8%").
 */
export function share(part: number, whole: number, places: 0 | 1 = 0): string {
  if (whole === 0 || part === 0) return '0%'
  if (part === whole) return '100%'
  const value = (part / whole) * 100
  if (value >= 99.95) return '>99.9%'
  if (value < 0.05) return '<0.1%'
  return places === 1 || value > 99 || value < 1 ? `${value.toFixed(1)}%` : `${Math.round(value)}%`
}
