import { existsSync } from "node:fs";
import { join, resolve } from "node:path";
import { extensionDistFolder } from "../manifest";
import type { BaseExtension } from "../manifest/interfaces";
import {
	isDev,
	processExecError,
	processPath,
	removeFiles,
	runCommand,
} from "../utils";

export function buildExtension(
	name: string,
	extension: BaseExtension,
	flags: string[],
) {
	const outputFolder = join(extensionDistFolder, name);
	if (existsSync(outputFolder)) {
		removeFiles([outputFolder]);
	}

	const script = isDev ? "dev" : "prod";

	try {
		runCommand(
			"pnpm",
			[`build:${script}`, outputFolder, ...flags],
			resolve(processPath, extension.root),
		);
	} catch (err) {
		throw processExecError(err as any);
	}
}
