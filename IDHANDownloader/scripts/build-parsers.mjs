import {spawnSync} from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import {createRequire} from "node:module";
import {fileURLToPath} from "node:url";

const directory = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const arguments_ = process.argv.slice(2);

function argument(name, fallback) {
    const index = arguments_.indexOf(name);
    if (index < 0) return fallback;
    if (arguments_[index + 1] === undefined) throw new Error(`Missing value for ${name}`);
    return path.resolve(arguments_[index + 1]);
}

const npmDirectory = argument("--npm-dir", directory);
const dependencyRoot = fs.realpathSync(path.join(npmDirectory, "node_modules"));
const require = createRequire(path.join(npmDirectory, "package.json"));
const ts = require("typescript");
const esbuild = require("esbuild");
const root = fs.realpathSync(argument("--source", path.join(directory, "premade")));
const outdir = argument("--outdir", path.join(directory, "dist"));
const config = argument("--config", path.join(directory, "tsconfig.json"));
const watching = arguments_.includes("--watch");
const allModules = arguments_.includes("--all-modules");
const analyzing = arguments_.includes("--analyze");
const manifestPath = path.join(outdir, ".idhan-bundles.json");

function inside(parent, file) {
    const relative = path.relative(parent, file);
    return relative !== "" && !relative.startsWith(`..${path.sep}`) && relative !== ".." && !path.isAbsolute(relative);
}

if (inside(root, outdir) || root === outdir) throw new Error("Bundle output must be outside the source directory");

function diagnostics(diagnostics_) {
    if (diagnostics_.length === 0) return false;
    console.error(ts.formatDiagnosticsWithColorAndContext(diagnostics_, {
        getCanonicalFileName: name => name,
        getCurrentDirectory: () => directory,
        getNewLine: () => "\n"
    }));
    return diagnostics_.some(item => item.category === ts.DiagnosticCategory.Error);
}

function generateClients() {
    for (const entry of fs.readdirSync(root, {withFileTypes: true})) {
        const packageDirectory = path.join(root, entry.name);
        if (!entry.isDirectory() || !fs.existsSync(path.join(packageDirectory, "openapi-ts.config.ts"))) continue;
        const generator = path.join(dependencyRoot, "@hey-api", "openapi-ts", "bin", "run.js");
        const result = spawnSync(process.execPath, [generator], {cwd: packageDirectory, encoding: "utf8"});
        if (result.error) throw result.error;
        if (result.status !== 0) {
            throw new Error(`API client generation failed for ${entry.name}:\n${result.stdout}${result.stderr}`);
        }
    }
}

function atomicWrite(file, contents) {
    fs.mkdirSync(path.dirname(file), {recursive: true});
    if (fs.existsSync(file) && fs.readFileSync(file).equals(Buffer.from(contents))) return;
    const temporary = `${file}.${process.pid}.tmp`;
    try {
        fs.writeFileSync(temporary, contents);
        fs.renameSync(temporary, file);
    } finally {
        fs.rmSync(temporary, {force: true});
    }
}

function bundleEntries(program) {
    const entries = [];
    for (const file of program.getRootFileNames()) {
        if (file.endsWith(".d.ts") || file.endsWith(".d.mts")) continue;
        if (!inside(root, fs.realpathSync(file))) throw new Error(`Source is outside the parser directory: ${file}`);


        const relative = path.relative(root, file);
        if (!allModules && relative.split(path.sep).includes("packages")) continue;


        const directory = path.dirname(file);
        const manifest = path.join(directory, "package.json");
        const entry = fs.existsSync(manifest) ? JSON.parse(fs.readFileSync(manifest, "utf8")).idhanParser : undefined;
        if (entry === undefined) {
            entries.push({in: file, out: relative.slice(0, -path.extname(relative).length)});
        } else if (path.resolve(directory, entry) === path.resolve(file)) {
            entries.push({in: file, out: path.dirname(relative)});
        }
    }

    return entries;
}


// Resolve imports against the selected npm installation, including workspace dependencies.
function npmResolveDirectory(importer) {
    if (inside(dependencyRoot, importer)) return path.dirname(importer);
    if (!inside(root, importer)) return npmDirectory;


    const relative = path.relative(root, path.dirname(importer));
    const workspace = path.join(npmDirectory, "premade", relative);
    return fs.existsSync(path.join(workspace, "package.json")) ? workspace : npmDirectory;
}


const parserRoot = {
    name: "parser-root",
    setup(build) {
        build.onResolve({filter: /^[^./]/}, args => {
            if (args.pluginData?.npmResolved || path.isAbsolute(args.path) || args.kind === "entry-point") return;

            return build.resolve(args.path, {
                kind: args.kind,
                resolveDir: npmResolveDirectory(args.importer),
                pluginData: {npmResolved: true}
            });
        });


        build.onLoad({filter: /./}, args => {
            const canonical = fs.realpathSync(args.path);
            if (!inside(root, canonical) && !inside(dependencyRoot, canonical)) {
                throw new Error(`Import is outside the parser directory: ${args.path}`);
            }
        });
    }
};


function publishBundles(outputs) {
    const previous = fs.existsSync(manifestPath) ? JSON.parse(fs.readFileSync(manifestPath, "utf8")) : [];
    const files = outputs.map(file => path.relative(outdir, file.path));


    for (const output of outputs) atomicWrite(output.path, output.contents);


    for (const old of previous) {
        const file = path.resolve(outdir, old);
        if (!inside(outdir, file)) throw new Error(`Invalid bundle manifest path: ${old}`);
        if (!files.includes(old)) fs.rmSync(file, {force: true});
    }


    atomicWrite(manifestPath, JSON.stringify(files.sort(), null, 2) + "\n");
    return files;
}


async function build(program) {
    if (diagnostics(ts.getPreEmitDiagnostics(program))) {
        if (!watching) process.exitCode = 1;
        return;
    }


    // Complete every bundle in memory before publishing any output. Standard decorators
    // are lowered to ES2022; QuickJS never needs a TypeScript parser or a Node API.
    const result = await esbuild.build({
        entryPoints: bundleEntries(program),
        nodePaths: [dependencyRoot],
        bundle: true,
        minify: true,
        sourcemap: "linked",
        sourcesContent: true,
        treeShaking: true,
        metafile: true,
        legalComments: "eof",
        splitting: false,
        format: "esm",
        platform: "neutral",
        mainFields: ["module", "main"],
        target: "es2022",
        outdir,
        tsconfig: config,
        write: false,
        logLevel: "silent",
        plugins: [parserRoot]
    });


    const analysis = await esbuild.analyzeMetafile(result.metafile, {verbose: true});
    const files = publishBundles(result.outputFiles);


    // Build reports stay outside the runtime bundle manifest and contain no source text.
    atomicWrite(path.join(outdir, ".idhan-metafile.json"), JSON.stringify(result.metafile, null, 2) + "\n");
    atomicWrite(path.join(outdir, ".idhan-analysis.txt"), analysis);
    if (analyzing) console.log(analysis);


    const bundleCount = files.filter(file => file.endsWith(".js")).length;
    console.log(`Built ${bundleCount} JavaScript bundles in ${outdir}`);
}

generateClients();

// CMake installs dependencies in its build directory; fixtures may also live outside
// the workspace. Resolve the same npm packages for TypeScript and esbuild.
const compilerOptions = {
    noEmit: true,
    baseUrl: npmDirectory,
    paths: {"*": ["node_modules/@types/*/index.d.ts", "node_modules/*"]}
};

if (watching) {
    let pending = Promise.resolve();
    const host = ts.createWatchCompilerHost(config, compilerOptions, ts.sys,
        ts.createSemanticDiagnosticsBuilderProgram,
        diagnostic => diagnostics([diagnostic]),
        diagnostic => console.log(ts.flattenDiagnosticMessageText(diagnostic.messageText, "\n")));
    host.afterProgramCreate = builder => {
        pending = pending.then(() => build(builder.getProgram())).catch(error => console.error(error));
    };
    ts.createWatchProgram(host);
} else {
    const parsed = ts.getParsedCommandLineOfConfigFile(config, compilerOptions, {
        ...ts.sys,
        onUnRecoverableConfigFileDiagnostic: diagnostic => {
            diagnostics([diagnostic]);
            process.exitCode = 1;
        }
    });
    if (parsed === undefined || diagnostics(parsed.errors)) {
        process.exitCode = 1;
    } else {
        try {
            await build(ts.createProgram(parsed.fileNames, parsed.options));
        } catch (error) {
            console.error(error);
            process.exitCode = 1;
        }
    }
}
