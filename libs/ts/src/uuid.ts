function randomHex(digits: number): string {
	let hex = '';
	for (let i = 0; i < digits; ++i)
		hex += Math.floor(Math.random() * 16).toString(16);
	return hex;
}

export function randomUuid(): string {
	const variant = (8 + Math.floor(Math.random() * 4)).toString(16);
	return `${randomHex(8)}-${randomHex(4)}-4${randomHex(3)}-${variant}${randomHex(3)}-${randomHex(12)}`;
}
