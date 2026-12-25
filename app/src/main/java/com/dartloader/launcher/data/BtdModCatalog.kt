package com.dartloader.launcher.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.nio.charset.StandardCharsets
import java.util.Locale
import java.util.zip.ZipInputStream

internal const val BTD_MOD_HELPER_DLL_NAME = "Btd6ModHelper.dll"

/** A mod entry using the same GitHub topic and ModHelperData conventions as the BTD Mod Helper browser. */
data class BtdModCatalogEntry(
    val identifier: String,
    val name: String,
    val author: String,
    val description: String,
    val version: String,
    val worksOnVersion: String,
    val repoOwner: String,
    val repoName: String,
    val branch: String,
    val subPath: String?,
    val dllName: String?,
    val zipName: String?,
    val namespace: String?,
    val manualDownload: Boolean,
    val dependencies: List<String>,
    val topics: List<String>,
    val stars: Int,
    val verified: Boolean,
    val repositoryUrl: String
)

data class BtdModCatalogPage(
    val mods: List<BtdModCatalogEntry>,
    val currentPage: Int,
    val hasMore: Boolean,
    val totalRepositories: Int,
    val forceVerifiedOnly: Boolean
)

data class BtdModDownload(
    val fileName: String,
    val bytes: ByteArray
)

/**
 * Reads the official BTD Mod Helper Mod Browser catalog: GitHub repositories tagged
 * `btd6-mod` / `btd6-mods`, plus their ModHelperData files and the helper's modders.json policy.
 */
class BtdModCatalogRepository {
    companion object {
        private const val API_ROOT = "https://api.github.com"
        private const val RAW_ROOT = "https://raw.githubusercontent.com"
        private const val MOD_HELPER_OWNER = "gurrenm3"
        private const val MOD_HELPER_REPO = "BTD-Mod-Helper"
        private const val MOD_HELPER_BRANCH = "master"
        private const val PAGE_SIZE = 30
        private const val SEARCH_MAX_RESULTS = 1000
        private const val MIN_GAME_VERSION_MAJOR = 40
        private val GAME_VERSION_MAJOR_REGEX = Regex("^\\s*v?(\\d+)", RegexOption.IGNORE_CASE)
        private const val MAX_METADATA_BYTES = 2 * 1024 * 1024
        private const val MAX_DOWNLOAD_BYTES = 128 * 1024 * 1024
        private const val MAX_DLL_BYTES = 96 * 1024 * 1024
        private const val MAX_UNPACKED_ARCHIVE_BYTES = 256L * 1024 * 1024
        private const val MAX_MONO_MODS = 100
        private const val POLICY_CACHE_MS = 15 * 60 * 1000L

        private val metadataFileNames = listOf(
            "ModHelperData.cs",
            "ModHelperData.json",
            "ModHelperData.txt"
        )
    }

    private data class ModderPolicy(
        val verified: Set<String> = emptySet(),
        val banned: Set<String> = emptySet(),
        val bannedMods: Set<String> = emptySet(),
        val forceVerifiedOnly: Boolean = false
    )

    private data class RepoPage(val repositories: List<JSONObject>, val totalCount: Int)

    @Volatile private var cachedPolicy: ModderPolicy? = null
    @Volatile private var cachedPolicyAtMs: Long = 0L

    suspend fun loadPage(page: Int): BtdModCatalogPage = withContext(Dispatchers.IO) {
        require(page >= 1) { "Catalog page must be 1 or greater" }
        val policy = loadModderPolicy()
        val standard = searchRepositories("btd6-mod", page, PAGE_SIZE)
        val monoRepos = if (page == 1) {
            searchRepositories("btd6-mods", 1, 100).repositories
        } else {
            emptyList()
        }

        val standardMods = loadRepositoryEntries(standard.repositories, policy)
        val monoMods = if (monoRepos.isEmpty()) emptyList() else loadMonoRepositoryEntries(monoRepos, policy)
        val allMods = (standardMods + monoMods)
            .filterNot { isBeforeGameVersion40(it.worksOnVersion) }
            .filter { !policy.forceVerifiedOnly || it.verified }
            .distinctBy { it.identifier.lowercase(Locale.ROOT) }
            .sortedWith(compareByDescending<BtdModCatalogEntry> { it.verified }.thenByDescending { it.stars }.thenBy { it.name.lowercase(Locale.ROOT) })

        BtdModCatalogPage(
            mods = allMods,
            currentPage = page,
            hasMore = page * PAGE_SIZE < minOf(standard.totalCount, SEARCH_MAX_RESULTS),
            totalRepositories = standard.totalCount,
            forceVerifiedOnly = policy.forceVerifiedOnly
        )
    }

    /** Resolve the moving latest release, then fetch only its official BTD6 helper DLL asset. */
    suspend fun downloadLatestBtdModHelper(): BtdModDownload = withContext(Dispatchers.IO) {
        val release = getJson("$API_ROOT/repos/$MOD_HELPER_OWNER/$MOD_HELPER_REPO/releases/latest")
        val assets = release.optJSONArray("assets") ?: JSONArray()
        val helperAsset = (0 until assets.length())
            .mapNotNull { assets.optJSONObject(it) }
            .firstOrNull { it.optString("name").equals(BTD_MOD_HELPER_DLL_NAME, ignoreCase = true) }
            ?: error("Latest BTD Mod Helper release does not publish $BTD_MOD_HELPER_DLL_NAME")
        val assetUrl = helperAsset.optString("browser_download_url")
            .takeIf { it.startsWith("https://github.com/", ignoreCase = true) }
            ?: error("GitHub returned an invalid BTD Mod Helper release asset URL")
        val bytes = getBytes(assetUrl, MAX_DLL_BYTES)
        val downloaded = unpackDownloadedAsset(
            BTD_MOD_HELPER_DLL_NAME,
            bytes,
            BTD_MOD_HELPER_DLL_NAME
        )
        BtdModDownload(downloaded.fileName, downloaded.bytes)
    }

    suspend fun download(entry: BtdModCatalogEntry): BtdModDownload = withContext(Dispatchers.IO) {
        require(entry.repoOwner.matches(Regex("[A-Za-z0-9_.-]+"))) { "Invalid GitHub owner in catalog entry" }
        require(entry.repoName.matches(Regex("[A-Za-z0-9_.-]+"))) { "Invalid GitHub repository in catalog entry" }

        val declaredDllName = entry.dllName?.takeIf {
            it.endsWith(".dll", ignoreCase = true) && isSafeAssetName(it)
        }
        val declaredZipName = entry.zipName?.takeIf {
            it.endsWith(".zip", ignoreCase = true) && isSafeAssetName(it)
        }
        val dllName = declaredDllName ?: deriveDllName(entry)
        val release = try {
            getJson("$API_ROOT/repos/${entry.repoOwner}/${entry.repoName}/releases/latest")
        } catch (error: Exception) {
            val message = error.message.orEmpty()
            if (message.contains("rate limit", ignoreCase = true) ||
                message.contains("HTTP 403", ignoreCase = true) ||
                message.contains("HTTP 429", ignoreCase = true)) throw error
            null
        }

        if (release != null) {
            val assets = release.optJSONArray("assets") ?: JSONArray()
            val selectedAsset = selectReleaseAsset(assets, dllName, declaredZipName)
            if (selectedAsset != null) {
                val assetUrl = selectedAsset.optString("browser_download_url")
                    .takeIf { it.startsWith("https://github.com/", ignoreCase = true) }
                    ?: error("GitHub returned an invalid release asset URL")
                val assetName = selectedAsset.optString("name").ifBlank { dllName ?: "mod.dll" }
                val bytes = getBytes(assetUrl, MAX_DOWNLOAD_BYTES)
                return@withContext unpackDownloadedAsset(assetName, bytes, declaredDllName)
            }
        }

        val fallbackName = declaredDllName ?: declaredZipName ?: dllName
            ?: error("This catalog entry has no DLL/ZIP download name and no matching release asset")
        val fallbackUrl = "https://github.com/${entry.repoOwner}/${entry.repoName}/releases/latest/download/${encodePath(fallbackName)}"
        val fallbackBytes = getBytes(fallbackUrl, MAX_DOWNLOAD_BYTES)
        unpackDownloadedAsset(fallbackName, fallbackBytes, declaredDllName)
    }

    private suspend fun loadRepositoryEntries(
        repositories: List<JSONObject>,
        policy: ModderPolicy
    ): List<BtdModCatalogEntry> = coroutineScope {
        val semaphore = Semaphore(permits = 8)
        repositories.map { repository ->
            async(Dispatchers.IO) {
                semaphore.withPermit {
                    runCatching { loadEntry(repository, null, policy) }.getOrNull()
                }
            }
        }.awaitAll().filterNotNull()
    }

    private suspend fun loadMonoRepositoryEntries(
        repositories: List<JSONObject>,
        policy: ModderPolicy
    ): List<BtdModCatalogEntry> = coroutineScope {
        val semaphore = Semaphore(permits = 4)
        repositories.map { repository ->
            async(Dispatchers.IO) {
                semaphore.withPermit {
                    runCatching {
                        val owner = repository.optJSONObject("owner")?.optString("login").orEmpty()
                        val name = repository.optString("name")
                        val branch = repository.optString("default_branch").ifBlank { "main" }
                            .let { validateGitHubPath(it) ?: "main" }
                        if (owner.isBlank() || name.isBlank()) return@runCatching emptyList()
                        val listUrl = rawUrl(owner, name, branch, "ModHelperMods.json")
                        val text = getText(listUrl, MAX_METADATA_BYTES, notFoundIsNull = true)
                            ?: return@runCatching emptyList()
                        val paths = JSONArray(text)
                        val boundedSize = minOf(paths.length(), MAX_MONO_MODS)
                        val results = (0 until boundedSize).map { index ->
                            paths.optString(index).takeIf { it.isNotBlank() }
                        }.filterNotNull()
                        results.mapNotNull { subPath ->
                            loadEntry(repository, subPath, policy)
                        }
                    }.getOrDefault(emptyList())
                }
            }
        }.awaitAll().flatten()
    }

    private suspend fun loadEntry(
        repository: JSONObject,
        requestedSubPath: String?,
        policy: ModderPolicy
    ): BtdModCatalogEntry? {
        val owner = repository.optJSONObject("owner")?.optString("login")?.takeIf { it.isNotBlank() } ?: return null
        val name = repository.optString("name").takeIf { it.isNotBlank() } ?: return null
        val repoIdentifier = "$owner/$name"
        val lowerOwner = owner.lowercase(Locale.ROOT)
        val lowerRepoIdentifier = repoIdentifier.lowercase(Locale.ROOT)
        if (lowerOwner in policy.banned || lowerRepoIdentifier in policy.bannedMods) return null
        val defaultBranch = repository.optString("default_branch").ifBlank { "main" }
            .let { validateGitHubPath(it) ?: "main" }
        val description = repository.optString("description").takeUnless { it == "null" }.orEmpty()
        val branch = extractDescriptionValue(description, "Mod\\s+Browser\\s+Branch")
            ?.let(::validateGitHubPath)
            ?: defaultBranch
        val dataPath = extractDescriptionValue(description, "Mod\\s*Helper\\s*Data")
        val normalizedSubPath = requestedSubPath?.trim('/')?.takeIf { it.isNotBlank() }
        val requestedIsFile = normalizedSubPath?.substringAfterLast('/')?.substringAfterLast('.')
            .orEmpty() in setOf("cs", "json", "txt")
        val candidates = when {
            requestedIsFile -> listOfNotNull(normalizedSubPath)
            else -> listOfNotNull(dataPath?.let { prefixedSubPath(normalizedSubPath, it) }) +
                metadataFileNames.map { prefixedSubPath(normalizedSubPath, it) }
        }

        var metadataText: String? = null
        for (candidate in candidates.distinct()) {
            val safeCandidate = validateGitHubPath(candidate) ?: continue
            metadataText = getText(rawUrl(owner, name, branch, safeCandidate), MAX_METADATA_BYTES, notFoundIsNull = true)
            if (metadataText != null) break
        }
        val source = metadataText ?: return null
        val fields = parseModHelperData(source)
        val declaredOwner = fields["RepoOwner"].orEmpty()
        val declaredRepo = fields["RepoName"].orEmpty()
        if (repository.optBoolean("fork") &&
            (declaredOwner.isBlank() || declaredRepo.isBlank() ||
                !declaredOwner.equals(owner, ignoreCase = true) || !declaredRepo.equals(name, ignoreCase = true))) {
            return null
        }

        val subPath = normalizedSubPath ?: fields["SubPath"]?.trim('/')?.takeIf { it.isNotBlank() }
        val dllName = fields["DllName"]?.takeIf { it.endsWith(".dll", ignoreCase = true) }
        val zipName = fields["ZipName"]?.takeIf { it.endsWith(".zip", ignoreCase = true) }
        if (!subPath.isNullOrBlank() && dllName.isNullOrBlank() && zipName.isNullOrBlank()) return null

        val version = fields["Version"].orEmpty().trim()
        if (!version.matches(Regex("^v?\\d+(?:\\.\\d+){0,2}(?:-[0-9A-Za-z.-]+)?(?:\\+[0-9A-Za-z.-]+)?$"))) return null

        val identifier = repoIdentifier + (subPath?.let { "/$it" } ?: "")
        if (identifier.lowercase(Locale.ROOT) in policy.bannedMods) {
            return null
        }

        val topics = buildList {
            val repoTopics = repository.optJSONArray("topics") ?: JSONArray()
            for (index in 0 until repoTopics.length()) add(repoTopics.optString(index))
            fields["ExtraTopics"]?.split(',')?.map(String::trim)?.filter(String::isNotBlank)?.let(::addAll)
        }.distinctBy { it.lowercase(Locale.ROOT) }

        val entry = BtdModCatalogEntry(
            identifier = identifier,
            name = fields["Name"]?.takeIf { it.isNotBlank() } ?: name,
            author = fields["Author"]?.takeIf { it.isNotBlank() } ?: owner,
            description = fields["Description"]?.takeIf { it.isNotBlank() } ?: description,
            version = version,
            worksOnVersion = fields["WorksOnVersion"].orEmpty(),
            repoOwner = owner,
            repoName = name,
            branch = branch,
            subPath = subPath,
            dllName = dllName,
            zipName = zipName,
            namespace = fields["Namespace"],
            manualDownload = fields["ManualDownload"].equals("true", ignoreCase = true),
            dependencies = fields["Dependencies"]?.split(',')?.map(String::trim)?.filter(String::isNotBlank) ?: emptyList(),
            topics = topics,
            stars = repository.optInt("stargazers_count"),
            verified = owner.lowercase(Locale.ROOT) in policy.verified,
            repositoryUrl = repository.optString("html_url", "https://github.com/$owner/$name")
        )
        return entry
    }

    private fun isBeforeGameVersion40(worksOnVersion: String): Boolean {
        val major = GAME_VERSION_MAJOR_REGEX
            .find(worksOnVersion)
            ?.groupValues
            ?.getOrNull(1)
            ?.toIntOrNull()
            ?: return false
        return major < MIN_GAME_VERSION_MAJOR
    }

    private fun searchRepositories(topic: String, page: Int, perPage: Int): RepoPage {
        val query = encodeQuery("topic:$topic fork:true")
        val url = "$API_ROOT/search/repositories?q=$query&per_page=$perPage&page=$page&sort=updated"
        val response = getJson(url)
        val reposJson = response.optJSONArray("items") ?: JSONArray()
        val repositories = (0 until reposJson.length()).mapNotNull { reposJson.optJSONObject(it) }
        return RepoPage(repositories, response.optInt("total_count"))
    }

    private fun loadModderPolicy(): ModderPolicy {
        val now = System.currentTimeMillis()
        cachedPolicy?.takeIf { now - cachedPolicyAtMs < POLICY_CACHE_MS }?.let { return it }
        val url = "$RAW_ROOT/$MOD_HELPER_OWNER/$MOD_HELPER_REPO/$MOD_HELPER_BRANCH/modders.json"
        val json = JSONObject(getText(url, MAX_METADATA_BYTES) ?: error("BTD Mod Helper policy file was empty"))
        val result = ModderPolicy(
            verified = json.arrayOrEmpty("verified").toStringSet()
                .mapTo(mutableSetOf()) { it.lowercase(Locale.ROOT) },
            banned = json.arrayOrEmpty("banned").toStringSet().mapTo(mutableSetOf()) { it.lowercase(Locale.ROOT) },
            bannedMods = json.arrayOrEmpty("bannedMods").toStringSet().mapTo(mutableSetOf()) { it.lowercase(Locale.ROOT) },
            forceVerifiedOnly = json.optBoolean("forceVerifiedOnly")
        )
        cachedPolicy = result
        cachedPolicyAtMs = now
        return result
    }

    private fun JSONObject.arrayOrEmpty(name: String): JSONArray = opt(name) as? JSONArray ?: JSONArray()

    private fun JSONArray.toStringSet(): Set<String> =
        (0 until length()).map { optString(it).trim() }.filter(String::isNotBlank).toSet()

    private fun parseModHelperData(source: String): Map<String, String> {
        val trimmed = source.trimStart()
        if (trimmed.startsWith("{")) {
            val json = runCatching { JSONObject(source) }.getOrNull() ?: return emptyMap()
            return listOf(
                "Name", "Description", "Icon", "DllName", "ZipName", "Author", "SubPath",
                "ExtraTopics", "WorksOnVersion", "Dependencies", "Version", "RepoName", "RepoOwner",
                "PrevRepoName", "PrevRepoOwner", "Namespace", "ManualDownload"
            ).mapNotNull { key ->
                if (!json.has(key) || json.isNull(key)) null else key to json.optString(key)
            }.toMap()
        }

        val fields = linkedMapOf<String, String>()
        val stringFields = listOf(
            "Name", "Description", "Icon", "DllName", "ZipName", "Author", "SubPath",
            "ExtraTopics", "WorksOnVersion", "Dependencies", "Version", "RepoName", "RepoOwner",
            "PrevRepoName", "PrevRepoOwner"
        )
        stringFields.forEach { key ->
            val pattern = "\\b${Regex.escape(key)}\\s*=\\s*\"((?:[^\"\\\\]|\\\\.)*)\""
            val value = Regex(pattern).find(source)?.groupValues?.getOrNull(1)?.let(::unescapeString)
            if (value != null) fields[key] = value
        }
        val rawDescription = Regex(
            "\\bDescription\\s*=\\s*\"\"\"\\s*([\\s\\S]*?)\\s*\"\"\"",
            RegexOption.DOT_MATCHES_ALL
        ).find(source)?.groupValues?.getOrNull(1)?.trimIndent()?.trim()
        if (!rawDescription.isNullOrBlank()) fields["Description"] = rawDescription

        val manual = Regex("\\bManualDownload\\s*=\\s*(true|false)", RegexOption.IGNORE_CASE)
            .find(source)?.groupValues?.getOrNull(1)
        if (manual != null) fields["ManualDownload"] = manual
        val namespace = Regex("\\bnamespace\\s+([A-Za-z_][A-Za-z0-9_]*(?:\\.[A-Za-z_][A-Za-z0-9_]*)*)")
            .find(source)?.groupValues?.getOrNull(1)
        if (namespace != null) fields["Namespace"] = namespace
        return fields
    }

    private fun unescapeString(value: String): String = value
        .replace("\\r\\n", "\n")
        .replace("\\n", "\n")
        .replace("\\r", "\r")
        .replace("\\t", "\t")
        .replace("\\\"", "\"")
        .replace("\\\\", "\\")

    private fun extractDescriptionValue(description: String, labelPattern: String): String? {
        val regex = Regex("$labelPattern\\s*:\\s*\"([A-Za-z0-9._\\-/ ]+)\"", RegexOption.IGNORE_CASE)
        return regex.find(description)?.groupValues?.getOrNull(1)?.trim()?.takeIf { it.isNotBlank() }
    }

    private fun prefixedSubPath(subPath: String?, path: String): String =
        if (subPath.isNullOrBlank()) path else "${subPath.trimEnd('/')}/${path.trimStart('/')}"

    private fun validateGitHubPath(path: String): String? {
        if (path.startsWith('/') || path.contains('\\')) return null
        val segments = path.split('/')
        if (segments.any { segment ->
                segment.isBlank() || segment == "." || segment == ".." || segment.any { it.isISOControl() }
            }) return null
        return path
    }

    private fun rawUrl(owner: String, repo: String, branch: String, path: String): String =
        "$RAW_ROOT/${encodePath(owner)}/${encodePath(repo)}/${encodePath(branch)}/${encodePath(path)}"

    private fun encodePath(value: String): String = value.split('/').joinToString("/") { segment ->
        URLEncoder.encode(segment, StandardCharsets.UTF_8.name()).replace("+", "%20")
    }

    private fun encodeQuery(value: String): String =
        URLEncoder.encode(value, StandardCharsets.UTF_8.name())

    private fun isSafeAssetName(name: String): Boolean =
        name.length <= 255 && name.isNotBlank() && name != "." && name != ".." &&
            '/' !in name && '\\' !in name && name.none { it.isISOControl() }

    private fun selectReleaseAsset(assets: JSONArray, dllName: String?, zipName: String?): JSONObject? {
        val all = (0 until assets.length()).mapNotNull { assets.optJSONObject(it) }
        return all.firstOrNull { !dllName.isNullOrBlank() && it.optString("name").equals(dllName, ignoreCase = true) }
            ?: all.firstOrNull { !zipName.isNullOrBlank() && it.optString("name").equals(zipName, ignoreCase = true) }
            ?: all.firstOrNull { it.optString("name").endsWith(".dll", ignoreCase = true) }
            ?: all.firstOrNull { it.optString("name").endsWith(".zip", ignoreCase = true) }
    }

    private fun deriveDllName(entry: BtdModCatalogEntry): String? {
        val candidate = entry.namespace?.takeIf { it.isNotBlank() }
            ?: entry.repoName.takeIf { it.isNotBlank() }
            ?: entry.name.takeIf { it.isNotBlank() }
        val pascal = candidate
            ?.replace(Regex("([a-z])([A-Z])"), "$1 $2")
            ?.split(Regex("[^A-Za-z0-9]+"))
            ?.filter(String::isNotBlank)
            ?.joinToString("") { part -> part.replaceFirstChar { it.uppercase() } }
        return pascal?.takeIf { it.isNotBlank() }?.plus(".dll")
    }

    private fun unpackDownloadedAsset(assetName: String, bytes: ByteArray, expectedDllName: String?): BtdModDownload {
        if (!assetName.endsWith(".zip", ignoreCase = true)) {
            if (bytes.size > MAX_DLL_BYTES) error("Downloaded DLL is too large (${bytes.size} bytes)")
            val name = assetName.substringAfterLast('/').takeIf { it.endsWith(".dll", true) }
                ?: expectedDllName
                ?: "${assetName.substringBeforeLast('.', assetName)}.dll"
            return BtdModDownload(name, bytes)
        }

        var firstDll: BtdModDownload? = null
        var totalExpandedBytes = 0L
        ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                val isDll = !entry.isDirectory && entry.name.endsWith(".dll", ignoreCase = true)
                val shouldCollect = isDll && (!expectedDllName.isNullOrBlank() || firstDll == null)
                val dllBytes = if (shouldCollect) ByteArrayOutputStream() else null
                var dllSize = 0
                val buffer = ByteArray(8192)
                while (true) {
                    val count = zip.read(buffer)
                    if (count < 0) break
                    totalExpandedBytes += count
                    if (totalExpandedBytes > MAX_UNPACKED_ARCHIVE_BYTES) {
                        error("Downloaded ZIP expands beyond the 256 MB safety limit")
                    }
                    if (dllBytes != null) {
                        dllSize += count
                        if (dllSize > MAX_DLL_BYTES) {
                            error("DLL inside the downloaded archive exceeds the size limit")
                        }
                        dllBytes.write(buffer, 0, count)
                    }
                }
                if (dllBytes != null) {
                    val fileName = entry.name.substringAfterLast('/')
                    val downloaded = BtdModDownload(expectedDllName ?: fileName, dllBytes.toByteArray())
                    if (expectedDllName.isNullOrBlank()) {
                        firstDll = downloaded
                    } else if (fileName.equals(expectedDllName, ignoreCase = true)) {
                        return downloaded
                    }
                }
                zip.closeEntry()
            }
        }
        if (!expectedDllName.isNullOrBlank()) error("Archive did not contain the expected $expectedDllName")
        return firstDll ?: error("Downloaded ZIP did not contain a DLL")
    }

    private fun getJson(url: String): JSONObject = JSONObject(getText(url, MAX_METADATA_BYTES) ?: error("Empty GitHub API response"))

    private fun getText(url: String, maxBytes: Int, notFoundIsNull: Boolean = false): String? {
        val bytes = requestBytes(url, maxBytes, notFoundIsNull) ?: return null
        return String(bytes, StandardCharsets.UTF_8)
    }

    private fun getBytes(url: String, maxBytes: Int): ByteArray =
        requestBytes(url, maxBytes, notFoundIsNull = false) ?: error("Empty response from $url")

    private fun requestBytes(url: String, maxBytes: Int, notFoundIsNull: Boolean): ByteArray? {
        val parsedUrl = URL(url)
        require(parsedUrl.protocol.equals("https", ignoreCase = true)) { "Only HTTPS downloads are allowed" }
        require(parsedUrl.host.lowercase(Locale.ROOT) in setOf("api.github.com", "raw.githubusercontent.com", "github.com")) {
            "Catalog requests are restricted to GitHub hosts"
        }
        val connection = (parsedUrl.openConnection() as HttpURLConnection).apply {
            connectTimeout = 15_000
            readTimeout = 45_000
            instanceFollowRedirects = true
            requestMethod = "GET"
            setRequestProperty("User-Agent", "DartLoader Android Mod Catalog")
            if (url.startsWith(API_ROOT)) {
                setRequestProperty("Accept", "application/vnd.github+json")
                setRequestProperty("X-GitHub-Api-Version", "2022-11-28")
            }
        }
        try {
            val status = connection.responseCode
            if (status == HttpURLConnection.HTTP_NOT_FOUND && notFoundIsNull) return null
            if (status !in 200..299) {
                val detail = runCatching { connection.errorStream?.bufferedReader()?.use { it.readText().take(500) } }.getOrNull()
                throw IOException("HTTP $status${detail?.takeIf { it.isNotBlank() }?.let { ": $it" }.orEmpty()}")
            }
            val declaredLength = connection.contentLengthLong
            if (declaredLength > maxBytes) throw IOException("Response exceeds the $maxBytes-byte limit")
            connection.inputStream.use { input ->
                val output = ByteArrayOutputStream(if (declaredLength in 1..maxBytes.toLong()) declaredLength.toInt() else 8192)
                val buffer = ByteArray(8192)
                var total = 0
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    total += count
                    if (total > maxBytes) throw IOException("Response exceeds the $maxBytes-byte limit")
                    output.write(buffer, 0, count)
                }
                return output.toByteArray()
            }
        } finally {
            connection.disconnect()
        }
    }
}
