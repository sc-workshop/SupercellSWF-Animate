const CPU_FEATURE_NAMES: Record<string, string> = {
	avx2: "AVX2",
	sse41: "SSE41",
	sse2: "SSE2",
	default: "DEFAULT",
	DEFAULT: "DEFAULT",
};

export function normalizeCpuFeature(value?: string): string {
	if (!value) return "SSE2";
	return CPU_FEATURE_NAMES[value] ?? value.toUpperCase();
}
