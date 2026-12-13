/*
* Copyright 2021 Axel Waggershauser
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*      http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*/

#include "BitMatrix.h"
#include "CharacterSet.h"
#include "CreateBarcode.h"
#include "GTIN.h"
#include "ReadBarcode.h"
#include "Utf.h"
#include "WriteBarcode.h"

#include <android/bitmap.h>
#include <chrono>
#include <exception>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

// Keep the linker from pulling libc++abi's demangler (~165 KB) into this
// build. Hidden visibility, so other libraries are unaffected.
extern "C" char* __cxa_demangle(const char*, char*, size_t*, int* status)
{
	if (status) {
		*status = -3; // invalid argument, prints the name and what
	}
	return nullptr;
}

#define PACKAGE "de/markusfisch/android/zxingcpp/ZxingCpp$"

using namespace ZXing;

static jstring C2JString(JNIEnv* env, const std::string& str)
{
	return env->NewStringUTF(str.c_str());
}

static std::string J2CString(JNIEnv* env, jstring str)
{
	// Buffer size must be in bytes.
	const jsize size = env->GetStringUTFLength(str);
	std::string res(size, 0);

	// Translates 'len' number of Unicode characters into modified
	// UTF-8 encoding and place the result in the given buffer.
	const jsize len = env->GetStringLength(str);
	env->GetStringUTFRegion(str, 0, len, res.data());

	return res;
}

static jobject ThrowJavaException(JNIEnv* env, const char* message)
{
	jclass jcls = env->FindClass("java/lang/RuntimeException");
	env->ThrowNew(jcls, message);
	return nullptr;
}

static jbyteArray CreateByteArray(JNIEnv* env, const void* data,
	unsigned int length)
{
	auto size = static_cast<jsize>(length);
	jbyteArray byteArray = env->NewByteArray(size);
	env->SetByteArrayRegion(
		byteArray, 0, size, reinterpret_cast<const jbyte*>(data));
	return byteArray;
}

static jbyteArray CreateByteArray(JNIEnv* env,
	const std::vector<uint8_t>& byteArray)
{
	return CreateByteArray(env, reinterpret_cast<const void*>(byteArray.data()),
		byteArray.size());
}

static jobject CreateBitMatrix(JNIEnv* env, int width, int height,
	jbyteArray data)
{
	jclass cls = env->FindClass(PACKAGE "BitMatrix");
	auto constructor = env->GetMethodID(
		cls, "<init>", "(II[B)V");
	return env->NewObject(cls, constructor, width, height, data);
}

static jobject CreateBitMatrix(JNIEnv* env, const Matrix<uint8_t>& bm)
{
	return CreateBitMatrix(env, bm.width(), bm.height(),
		CreateByteArray(env, bm.data(), bm.size()));
}

static jobject CreateGTIN(JNIEnv* env, const std::string& country,
	const std::string& addOn, const std::string& price,
	const std::string& issueNumber)
{
	jclass cls = env->FindClass(PACKAGE "GTIN");
	auto constructor = env->GetMethodID(
		cls, "<init>",
		"(Ljava/lang/String;"
			"Ljava/lang/String;"
			"Ljava/lang/String;"
			"Ljava/lang/String;)V");
	return env->NewObject(
		cls, constructor,
		C2JString(env, country),
		C2JString(env, addOn),
		C2JString(env, price),
		C2JString(env, issueNumber));
}

static jobject CreateOptionalGTIN(JNIEnv* env, const Barcode& result)
{
	try {
		auto country = GTIN::LookupCountryIdentifier(
			result.text(TextMode::Plain),
			result.format());
		auto addOn = GTIN::EanAddOn(result);
		return country.empty()
			? nullptr
			: CreateGTIN(
				env,
				country,
				addOn,
				GTIN::Price(addOn),
				GTIN::IssueNr(addOn));
	} catch (const std::exception& e) {
		// Because invalid GTIN data can lead to exceptions, in which case
		// we don't want to discard the whole result.
		return nullptr;
	}
}

static jobject CreateOptionalBitMatrix(JNIEnv* env, const Barcode& result)
{
	auto bm = result.symbolBitMatrix().copy();
	bm.flipAll();
	return CreateBitMatrix(env, ToMatrix<uint8_t>(bm));
}

static jobject CreateAndroidPoint(JNIEnv* env, const PointT<int>& point)
{
	jclass cls = env->FindClass("android/graphics/Point");
	auto constructor = env->GetMethodID(cls, "<init>", "(II)V");
	return env->NewObject(cls, constructor, point.x, point.y);
}

static jobject CreatePosition(JNIEnv* env, const Position& position)
{
	jclass cls = env->FindClass(PACKAGE "Position");
	auto constructor = env->GetMethodID(
		cls, "<init>",
		"(Landroid/graphics/Point;"
		"Landroid/graphics/Point;"
		"Landroid/graphics/Point;"
		"Landroid/graphics/Point;"
		"D)V");
	return env->NewObject(
		cls, constructor,
		CreateAndroidPoint(env, position.topLeft()),
		CreateAndroidPoint(env, position.topRight()),
		CreateAndroidPoint(env, position.bottomLeft()),
		CreateAndroidPoint(env, position.bottomRight()),
		position.orientation());
}

static jobject CreateBarcodeFormat(JNIEnv* env, BarcodeFormat format)
{
	static std::map<BarcodeFormat, jobject> cache;
	static std::mutex mutex;
	std::scoped_lock<std::mutex> lock(mutex);
	if (cache.empty()) {
		jclass cls = env->FindClass(PACKAGE "BarcodeFormat");
		jmethodID values = env->GetStaticMethodID(cls, "values", "()[L" PACKAGE "BarcodeFormat;");
		auto enumValues = static_cast<jobjectArray>(env->CallStaticObjectMethod(cls, values));
		jmethodID getValue = env->GetMethodID(cls, "getValue", "()I");
		for (int i = 0, size = env->GetArrayLength(enumValues); i < size; ++i) {
			jobject obj = env->GetObjectArrayElement(enumValues, i);
			cache[BarcodeFormat(env->CallIntMethod(obj, getValue))] = env->NewGlobalRef(obj);
		}
	}
	if (cache.count(format) == 0) {
		throw std::invalid_argument("Invalid format");
	}
	return cache[format];
}

static jobject CreateEnum(JNIEnv* env, const char* enumClass, int value)
{
	jclass cls = env->FindClass(enumClass);
	jmethodID values = env->GetStaticMethodID(cls, "values", ("()[L" + std::string(enumClass) + ";").c_str());
	auto enumValues = static_cast<jobjectArray>(env->CallStaticObjectMethod(cls, values));
	return env->GetObjectArrayElement(enumValues, value);
}

static jobject CreateError(JNIEnv* env, const Error& error)
{
	jclass cls = env->FindClass(PACKAGE "Error");
	auto constructor = env->GetMethodID(
		cls, "<init>",
		"(L" PACKAGE "ErrorType;"
		"Ljava/lang/String;)V");
	return env->NewObject(
		cls, constructor,
		CreateEnum(env, PACKAGE "ErrorType", static_cast<int>(error.type())),
		C2JString(env, error.msg()));
}

static jobject CreateContentType(JNIEnv* env, ContentType contentType)
{
	return CreateEnum(env, PACKAGE "ContentType", static_cast<int>(contentType));
}

static jobject CreateResult(JNIEnv* env, const Barcode& result)
{
	jclass cls = env->FindClass(PACKAGE "Result");
	auto constructor = env->GetMethodID(
		cls, "<init>",
		"(L" PACKAGE "BarcodeFormat;"
		"L" PACKAGE "ContentType;"
		"Ljava/lang/String;"
		"L" PACKAGE "Position;"
		"I"
		"[B"
		"Ljava/lang/String;"
		"Ljava/lang/String;"
		"I"
		"I"
		"Ljava/lang/String;"
		"Z"
		"I"
		"I"
		"Ljava/lang/String;"
		"L" PACKAGE "BitMatrix;"
		"L" PACKAGE "GTIN;"
		"L" PACKAGE "Error;)V");
	return env->NewObject(
		cls, constructor,
		CreateBarcodeFormat(env, result.format()),
		CreateContentType(env, result.contentType()),
		C2JString(env, result.text()),
		CreatePosition(env, result.position()),
		result.orientation(),
		CreateByteArray(env, result.bytes()),
		C2JString(env, result.ecLevel()),
		C2JString(env, result.symbologyIdentifier()),
		result.sequenceSize(),
		result.sequenceIndex(),
		C2JString(env, result.sequenceId()),
		result.readerInit(),
		result.dataMask(),
		result.lineCount(),
		C2JString(env, result.version()),
		CreateOptionalBitMatrix(env, result),
		CreateOptionalGTIN(env, result),
		result.error() ? CreateError(env, result.error()) : nullptr);
}

// Expects a function that returns the barcodes. Everything that function
// acquires is released before a Java exception is thrown, because most JNI
// functions must not be called while an exception is pending.
template<typename F>
static jobject Read(JNIEnv* env, F readBarcodes)
{
	try {
		auto results = readBarcodes();
		if (!results.empty()) {
			// Only allocate when something is found.
			auto cls = env->FindClass("java/util/ArrayList");
			auto list = env->NewObject(cls,
				env->GetMethodID(cls, "<init>", "()V"));
			auto add = env->GetMethodID(cls, "add", "(Ljava/lang/Object;)Z");
			for (const auto& result: results) {
				env->CallBooleanMethod(list, add, CreateResult(env, result));
			}
			return list;
		} else {
			return nullptr;
		}
	} catch (const std::exception& e) {
		return ThrowJavaException(env, e.what());
	} catch (...) {
		return ThrowJavaException(env, "Unknown exception");
	}
}

static bool GetBooleanField(JNIEnv* env, jclass cls, jobject hints,
	const char* name)
{
	return env->GetBooleanField(hints, env->GetFieldID(cls, name, "Z"));
}

static int GetIntField(JNIEnv* env, jclass cls, jobject hints,
	const char* name)
{
	return env->GetIntField(hints, env->GetFieldID(cls, name, "I"));
}

static int GetEnumOrdinal(JNIEnv* env, jobject obj)
{
	return env->CallIntMethod(obj, env->GetMethodID(env->GetObjectClass(obj), "ordinal", "()I"));
}

static BarcodeFormats GetFormats(JNIEnv* env, jclass hintClass, jobject hints)
{
	auto formatArray = (jobjectArray) env->CallObjectMethod(
		env->GetObjectField(
			hints,
			env->GetFieldID(hintClass, "formats", "Ljava/util/Set;")),
		env->GetMethodID(
			env->FindClass("java/util/Set"),
			"toArray",
			"()[Ljava/lang/Object;"));
	if (!formatArray) {
		return {};
	}
	auto getValue = env->GetMethodID(
		env->FindClass(PACKAGE "BarcodeFormat"),
		"getValue", "()I");
	std::vector<BarcodeFormat> formatVec;
	for (int i = 0, size = env->GetArrayLength(formatArray); i < size; ++i) {
		auto format = env->GetObjectArrayElement(formatArray, i);
		formatVec.push_back(BarcodeFormat(env->CallIntMethod(format, getValue)));
	}
	return BarcodeFormats(std::move(formatVec));
}

static ReaderOptions CreateReaderOptions(JNIEnv* env, jobject hints)
{
	jclass cls = env->GetObjectClass(hints);
	return ReaderOptions()
		.setFormats(GetFormats(env, cls, hints))
		.setTryHarder(GetBooleanField(env, cls, hints, "tryHarder"))
		.setTryRotate(GetBooleanField(env, cls, hints, "tryRotate"))
		.setTryInvert(GetBooleanField(env, cls, hints, "tryInvert"))
		.setTryDownscale(GetBooleanField(env, cls, hints, "tryDownscale"))
		.setIsPure(GetBooleanField(env, cls, hints, "isPure"))
		.setBinarizer(static_cast<Binarizer>(GetEnumOrdinal(env,
			env->GetObjectField(hints, env->GetFieldID(cls, "binarizer", "L" PACKAGE "Binarizer;")))))
		.setDownscaleFactor(GetIntField(env, cls, hints, "downscaleFactor"))
		.setDownscaleThreshold(GetIntField(env, cls, hints, "downscaleThreshold"))
		.setMinLineCount(GetIntField(env, cls, hints, "minLineCount"))
		.setMaxNumberOfSymbols(GetIntField(env, cls, hints, "maxNumberOfSymbols"))
		.setTryCode39ExtendedMode(GetBooleanField(env, cls, hints, "tryCode39ExtendedMode"))
		.setValidateOptionalChecksum(
			GetBooleanField(env, cls, hints, "validateOptionalChecksum") ||
			GetBooleanField(env, cls, hints, "validateCode39CheckSum") ||
			GetBooleanField(env, cls, hints, "validateITFCheckSum"))
		.setReturnErrors(GetBooleanField(env, cls, hints, "returnErrors"))
		.setEanAddOnSymbol(static_cast<EanAddOnSymbol>(GetEnumOrdinal(env,
			env->GetObjectField(hints, env->GetFieldID(cls, "eanAddOnSymbol", "L" PACKAGE "EanAddOnSymbol;")))))
		.setTextMode(static_cast<TextMode>(GetEnumOrdinal(env,
			env->GetObjectField(hints, env->GetFieldID(cls, "textMode", "L" PACKAGE "TextMode;")))));
}

extern "C" JNIEXPORT jobject JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_readYBuffer(
	JNIEnv* env, jobject, jobject yBuffer, jint rowStride,
	jint left, jint top, jint width, jint height, jint rotation,
	jobject hints)
{
	const uint8_t* pixels = static_cast<uint8_t*>(
		env->GetDirectBufferAddress(yBuffer));

	return Read(env, [&] {
		auto image = ImageView{
			pixels + top * rowStride + left,
			width,
			height,
			ImageFormat::Lum,
			rowStride
		}.rotated(rotation);

		return ReadBarcodes(image, CreateReaderOptions(env, hints));
	});
}

extern "C" JNIEXPORT jobject JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_readByteArray(
	JNIEnv* env, jobject, jbyteArray yuvData, jint rowStride,
	jint left, jint top, jint width, jint height, jint rotation,
	jobject hints)
{
	auto *pixels = env->GetByteArrayElements(yuvData, nullptr);

	auto result = Read(env, [&] {
		auto image = ImageView{
			reinterpret_cast<uint8_t*>(pixels) + top * rowStride + left,
			width,
			height,
			ImageFormat::Lum,
			rowStride
		}.rotated(rotation);

		return ReadBarcodes(image, CreateReaderOptions(env, hints));
	});
	// This is safe to call with a pending exception.
	env->ReleaseByteArrayElements(yuvData, pixels, 0);

	return result;
}

struct LockedPixels
{
	JNIEnv* env;
	jobject bitmap;
	void* pixels = nullptr;

	LockedPixels(JNIEnv* env, jobject bitmap) : env(env), bitmap(bitmap) {
		if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) {
			pixels = nullptr;
		}
	}

	operator const uint8_t*() const {
		return static_cast<const uint8_t*>(pixels);
	}

	virtual ~LockedPixels() {
		if (pixels) {
			AndroidBitmap_unlockPixels(env, bitmap);
		}
	}
};

extern "C" JNIEXPORT jobject JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_readBitmap(
	JNIEnv* env, jobject, jobject bitmap,
	jint left, jint top, jint width, jint height, jint rotation,
	jobject hints)
{
	AndroidBitmapInfo bmInfo;
	AndroidBitmap_getInfo(env, bitmap, &bmInfo);

	ImageFormat fmt;
	switch (bmInfo.format) {
	case ANDROID_BITMAP_FORMAT_A_8: fmt = ImageFormat::Lum; break;
	case ANDROID_BITMAP_FORMAT_RGBA_8888: fmt = ImageFormat::RGBA; break;
	default: return ThrowJavaException(env, "Unsupported format");
	}

	return Read(env, [&] {
		auto pixels = LockedPixels(env, bitmap);

		if (!pixels) {
			throw std::runtime_error("Failed to lock/Read AndroidBitmap data");
		}

		auto image = ImageView{
			pixels,
			(int)bmInfo.width,
			(int)bmInfo.height,
			fmt,
			(int)bmInfo.stride
		}.cropped(left, top, width, height).rotated(rotation);

		return ReadBarcodes(image, CreateReaderOptions(env, hints));
	});
}

static std::string ResolveErrorLevel(
	BarcodeFormat barcodeFormat,
	int eccLevel)
{
	std::string s;

	if (barcodeFormat == BarcodeFormat::QRCode ||
		barcodeFormat == BarcodeFormat::QRCodeModel1 ||
		barcodeFormat == BarcodeFormat::QRCodeModel2)
	{
		constexpr char QR_LEVELS[] = {'L', 'M', 'Q', 'H'};
		if (eccLevel >= 0 && eccLevel <= 8) {
			// Keep legacy 0..8 behavior:
			// 0..2 -> L, 3..4 -> M, 5..6 -> Q, 7..8 -> H.
			int index = eccLevel <= 2 ? 0 : (eccLevel - 1) / 2;
			s = "ecLevel=";
			s.push_back(QR_LEVELS[index]);
		}
	} else if (barcodeFormat == BarcodeFormat::MicroQRCode) {
		constexpr char MQR_LEVELS[] = {'L', 'M', 'Q'};
		if (eccLevel >= 0 && eccLevel <= 8) {
			// Micro QR supports L/M/Q only; use same breakpoints as QR, fold H into Q.
			int index = eccLevel <= 2 ? 0 : (eccLevel <= 4 ? 1 : 2);
			s = "ecLevel=";
			s.push_back(MQR_LEVELS[index]);
		}
	} else if (barcodeFormat == BarcodeFormat::RMQRCode) {
		if (eccLevel >= 0 && eccLevel <= 8) {
			// rMQR supports M/H only; use same breakpoints as QR, fold L/M/Q into M.
			s = eccLevel >= 7 ? "ecLevel=H" : "ecLevel=M";
		}
	} else if (barcodeFormat == BarcodeFormat::Aztec ||
		barcodeFormat == BarcodeFormat::AztecCode ||
		barcodeFormat == BarcodeFormat::AztecRune)
	{
		if (eccLevel >= 0 && eccLevel <= 8) {
			// Keep legacy 0..8 behavior used by old writer: percent = level * 100 / 8.
			s = "ecLevel=" + std::to_string(eccLevel * 100 / 8) + "%";
		}
	} else if (eccLevel >= 0 && eccLevel <= 8) {
		s = "ecLevel=" + std::to_string(eccLevel);
	}

	return s;
}

static Barcode CreateWriterBarcode(
	JNIEnv* env,
	const std::string& content,
	CharacterSet encoding,
	jstring format,
	jint eccLevel)
{
	auto barcodeFormat = BarcodeFormatFromString(J2CString(env, format));
	std::string s;
	if (eccLevel >= 0) {
		s = ResolveErrorLevel(barcodeFormat, eccLevel);
	}
	if (encoding != CharacterSet::Unknown &&
		encoding != CharacterSet::UTF8)
	{
		if (!s.empty()) {
			s += ",";
		}
		s += "eci=" + ToString(encoding);
	}

	auto options = CreatorOptions(barcodeFormat, s);
	return encoding == CharacterSet::UTF8
		? CreateBarcodeFromText(content, options)
		: CreateBarcodeFromBytes(content, options);
}

static Matrix<uint8_t> ScaleImageToMatrix(
	const ImageView& image,
	jint width,
	jint height)
{
	int scale = 1;
	if (width > 0 && height > 0 &&
		width >= image.width() &&
		height >= image.height())
	{
		scale = std::min(width / image.width(), height / image.height());
	}

	Matrix<uint8_t> matrix(
		image.width() * scale,
		image.height() * scale,
		0xff);
	for (int y = 0; y < image.height(); ++y) {
		for (int x = 0; x < image.width(); ++x) {
			const uint8_t value = *image.data(x, y);
			for (int sy = 0; sy < scale; ++sy) {
				for (int sx = 0; sx < scale; ++sx) {
					matrix.set(
						x * scale + sx,
						y * scale + sy,
						value);
				}
			}
		}
	}
	return matrix;
}

static jobject Encode(
	JNIEnv* env,
	const std::string& content,
	CharacterSet encoding,
	jstring format,
	jint width,
	jint height,
	jboolean addQuietZones,
	jint eccLevel)
{
	try {
		auto barcode = CreateWriterBarcode(
			env,
			content,
			encoding,
			format,
			eccLevel);

		if (!barcode.isValid()) {
			ThrowJavaException(env, barcode.error().msg().c_str());
			return nullptr;
		}

		// Use zint for linear barcodes but avoid it for all other
		// types because zint doesn't generate reasonable margins for
		// other barcodes.
		if (barcode.format() & BarcodeFormat::AllLinear) {
			auto image = WriteBarcodeToImage(
				barcode,
				WriterOptions().addQuietZones(addQuietZones));
			return CreateBitMatrix(
				env,
				ScaleImageToMatrix(image, width, height));
		}

		auto bm = barcode.symbolBitMatrix().copy();
		bm.flipAll();
		auto inflated = Inflate(
			std::move(bm),
			width,
			height,
			addQuietZones ? 1 : 0);
		return CreateBitMatrix(env, ToMatrix<uint8_t>(inflated));
	} catch (const std::exception& e) {
		ThrowJavaException(env, e.what());
		return nullptr;
	}
}

extern "C" JNIEXPORT jobject JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_encodeString(
	JNIEnv* env, jobject, jstring text, jstring format,
	jint width, jint height, jboolean addQuietZones, jint eccLevel)
{
	return Encode(env, J2CString(env, text), CharacterSet::UTF8,
		format, width, height, addQuietZones, eccLevel);
}

extern "C" JNIEXPORT jobject JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_encodeByteArray(
	JNIEnv* env, jobject, jbyteArray data, jstring format,
	jint width, jint height, jboolean addQuietZones, jint eccLevel)
{
	auto bytes = env->GetByteArrayElements(data, nullptr);
	auto bitmap = Encode(env,
		std::string(
			reinterpret_cast<const char*>(bytes),
			env->GetArrayLength(data)),
		CharacterSet::BINARY,
		format, width, height, addQuietZones, eccLevel);
	env->ReleaseByteArrayElements(data, bytes, 0);
	return bitmap;
}

static jstring EncodeAsSvg(
	JNIEnv* env,
	const std::string& content,
	CharacterSet encoding,
	jstring format,
	jboolean addQuietZones,
	jint eccLevel)
{
	try {
		auto barcode = CreateWriterBarcode(
			env,
			content,
			encoding,
			format,
			eccLevel);

		if (!barcode.isValid()) {
			ThrowJavaException(env, barcode.error().msg().c_str());
			return nullptr;
		}

		return C2JString(
			env,
			WriteBarcodeToSVG(
				barcode,
				WriterOptions().addQuietZones(addQuietZones)));
	} catch (const std::exception& e) {
		ThrowJavaException(env, e.what());
		return nullptr;
	}
}

extern "C" JNIEXPORT jstring JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_encodeStringAsSvg(
	JNIEnv* env, jobject, jstring text, jstring format,
	jboolean addQuietZones, jint eccLevel)
{
	return EncodeAsSvg(
		env,
		J2CString(env, text),
		CharacterSet::UTF8,
		format,
		addQuietZones,
		eccLevel);
}

extern "C" JNIEXPORT jstring JNICALL
Java_de_markusfisch_android_zxingcpp_ZxingCpp_encodeByteArrayAsSvg(
	JNIEnv* env, jobject, jbyteArray data, jstring format,
	jboolean addQuietZones, jint eccLevel)
{
	auto bytes = env->GetByteArrayElements(data, nullptr);
	auto svg = EncodeAsSvg(
		env,
		std::string(
			reinterpret_cast<const char*>(bytes),
			env->GetArrayLength(data)),
		CharacterSet::BINARY,
		format,
		addQuietZones,
		eccLevel);
	env->ReleaseByteArrayElements(data, bytes, 0);
	return svg;
}
