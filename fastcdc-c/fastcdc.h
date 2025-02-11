/**
 * This is an implementation of fastCDC
 * The origin paper is Wen Xia, Yukun Zhou, Hong Jiang, Dan Feng, Yu Hua, Yuchong Hu, Yucheng Zhang, Qing Liu, "FastCDC: a Fast and Efficient Content-Defined Chunking Approach for Data Deduplication", in Proceedings of USENIX Annual Technical Conference (USENIX ATC'16), Denver, CO, USA, June 22–24, 2016, pages: 101-114
 * and Wen Xia, Xiangyu Zou, Yukun Zhou, Hong Jiang, Chuanyi Liu, Dan Feng, Yu Hua, Yuchong Hu, Yucheng Zhang, "The Design of Fast Content-Defined Chunking for Data Deduplication based Storage Systems", IEEE Transactions on Parallel and Distributed Systems (TPDS), 2020
 *
 */ 

#include <openssl/md5.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <zlib.h>
#include "uthash.h"

// predefined Gear Mask
// uint64_t GEARv2[256] = {
//     0xdc377e207d3c5d43, 0x626790b237a4ab52, 0xfad9bf3a472cfe4d,
//     0xa2a6bc5395bbce52, 0xce0a8e4ef2f3ee3f, 0xb4b5b36cf31b4d66,
//     0x468f4da9d12660f7, 0x9005e918384c13d0, 0x29ba77f861e74697,
//     0x8237cf1734b2c668, 0xee06f9f1df6ced7b, 0x142936b9399add6a,
//     0xcb3c0a27878d6de5, 0x49b827acbe6d77ac, 0x65903aad1d6c1e9f,
//     0x7a7c66f221cf20ca, 0x9a0f5565415a795,  0xbe5a882391e5527e,
//     0x14d2a06077f8339d, 0xcad2bce34bf19652, 0x5541cc588464c621,
//     0xc44d981a4aa21e70, 0xb5f4dbb200e75029, 0xa0fc23f2eef70334,
//     0xfe36dbfaed334ef3, 0xdd1b785765b2bb6,  0xcc3461a160502f47,
//     0x64b1c122c7083b1a, 0x388e6a418b6fd359, 0x65809585f16ab490,
//     0x3eb1ec4b9577e4c7, 0xd80e411261617dd8, 0x7da08fd8df71e169,
//     0xa20af93edb933a86, 0x59fb1b86e1ff5415, 0x5b596e7a23e7af9a,
//     0x50a905ffc0a402c3, 0x3a8cefabefd9dbbe, 0xc9762597ccab4a09,
//     0xd8de3774872f3efe, 0xc9f1075d9ebc3c51, 0x3b55ac8bfcf8f51e,
//     0xe4e88fb0fa555bd1, 0xfa725ab5e019900a, 0x4be7597f3fcb499d,
//     0xe108b91410eb4788, 0xb9f7fc4896cbf4c3, 0x8cdaddac2fc852ee,
//     0x5c1d3439307f3d03, 0x60e5ae5e93c82d50, 0x340d48d6be8c5b09,
//     0x9a02c3be5b6c05e8, 0x56014afc31084d83, 0x85b888f604ea56f2,
//     0x5cb1a8a10079cb23, 0xc52b57c63ff9a0ca, 0xf35659fc64e0143,
//     0xbdf325035c594f38, 0xd1f8101a35320afd, 0xe899458626d703f8,
//     0xbf97f530ac049837, 0x895021a6620ae70,  0x948596cd24280401,
//     0x471f6accca7627f4, 0x4a129ff1164598bd, 0x71405c568bef229e,
//     0x4fda2755c3737887, 0x909a3cc70ee44b32, 0xd1a8a3c3dc9fd44d,
//     0x5ebb36a043ede1ca, 0xf6a89a10d5e68b53, 0xd9bf7a1aaa5016b2,
//     0x71030478353d66cb, 0x6806d8ba045b5ae0, 0xa7672b4808466f67,
//     0xf93e0da0d5011f0a, 0xa8aeeeec63465029, 0xe958e539a532a76e,
//     0xfd8bf78ab9628da1, 0xca1eb1fe8a769e6a, 0x2a96875d6c8f9257,
//     0x501c523d559d7d12, 0x9b7e72aa3d7f1a65, 0x25554c1d398077a,
//     0xcdd8af6cd9c471e1, 0x39bea30bd9a49e,   0x233b737e0eeee721,
//     0xd6d57c6896b14ed4, 0x8dabe80e8c70e265, 0x1b859ed8c291ddbc,
//     0x6b3385f41e0a598b, 0xcf05250d14390e94, 0xc58d5e7d9c8b9f73,
//     0x49a5c7a9ba27febc, 0x4841a129f0804005, 0xe7ffa313ce3144a,
//     0x13d8768f158b32cb, 0x5d4a2c0fe9cd7afe, 0xe5d0ae6ab568df33,
//     0xd5e94a4243d9b506, 0xc6dc1d3da6a23d23, 0xf3b4295d0dd364f2,
//     0x57750173991256b5, 0x119097313522fa6a, 0xbeecd02c90273c43,
//     0xef69efdc30e9077e, 0xcf28f3bbba364c83, 0xc8b80c742bfdd966,
//     0x83f12924c9400e15, 0xa35b3222d11d583e, 0x9c9a9d426cde5fdd,
//     0xf298ed021e76023a, 0xb9e8b29602ced7f3, 0x853af80c4f919742,
//     0x505b7d96bf01b253, 0xa318b2bff19ed50c, 0x5308029ce76f358f,
//     0x9a398f26b33f24a,  0x74595977a450ca7b, 0x4e8468ce85680390,
//     0x2436fba706b7bf67, 0xfc0923f5563e8424, 0x5fcbfacf4f88506b,
//     0xbe722684e90680f2, 0x1119ab5f71bd737d, 0xc739c71894e34ba8,
//     0xcd822b0cb4e2e159, 0x67b583610a0410e0, 0xae18b6eb024bdfdb,
//     0x865951f3e76f5834, 0x18eebfb065ebcb59, 0xd35f0999dd5e5b00,
//     0x241ad24ae452fe07, 0x942b4c3c79dd1dbe, 0x99b14f06198c22a7,
//     0xe2987fcf99376312, 0x844daa9a945c9067, 0xfa234ecf470184dc,
//     0x6d97ccd39c1eb593, 0x8bf12e40249118d0, 0x923f72bcdb934d2f,
//     0x69bd5c907fc76c8e, 0xe5827868949fc4f3, 0x4f5d13c3d6e20e0a,
//     0xb3646a9d0111233,  0xf0af68353b17c0c8, 0xc920f56447f90673,
//     0x8960c8168641fe16, 0xfee91d454a19219,  0xb25b446e135cf6b2,
//     0x761b04f2362314f9, 0xa151afe2fb1ff5be, 0x2e973d6af5de4037,
//     0x485c4501258ab54c, 0xf21bd1e05d869951, 0xd79097aaa1050314,
//     0x2b5e8c12e04ff4f9, 0x4e43a881e78d9764, 0x16d02eca685abdab,
//     0x7913757d06ccfaec, 0x513242305e9af1ef, 0xc847965583801b62,
//     0x8862452b0de8c5e5, 0xce5ae051740dea5a, 0x1a028ca4bb2875a3,
//     0x5680bba4aad7ffa6, 0x324d2adfb43a331b, 0xe456b7b1c0301b68,
//     0x7801a00c795d859d, 0x41bdd48db6ae14a,  0x5fa8107e14c841fb,
//     0xd0e4bdea28bef85c, 0x77bdb5eb30614b89, 0xdefa9fd302bbd858,
//     0x8a54bfa54688dad,  0x682ec11a915f0980, 0xc4af0b1c0ffec719,
//     0xf76fd41604e89104, 0xeb01bf3d9ced6817, 0xa87180c091474c6e,
//     0x351bdb3557277969, 0xee81b4ce09b723aa, 0x3bd353a36b05adb,
//     0x7bcb44892055af78, 0xadfb4e960a0ca951, 0x2273bad9b4ac3d74,
//     0xebb4454444aaa94b, 0xe686846acad641a8, 0x6a6c096404d1c7a3,
//     0x3d857f91fc5f6232, 0x5c63557a89fa3a27, 0x3ee7bc50de6d3e04,
//     0x2490253782ef8a57, 0xad4d59ff8fa5f4c,  0x1c01a62b4c726533,
//     0x9ef66ba35cb5ab2e, 0x4c47d62317d71cdf, 0x2a40c557d5a3f2a0,
//     0xf758338d53442abd, 0x1eaefcd073bcdd10, 0xb9833e0eb50e8fd7,
//     0x8c966374151a67b6, 0x3edf7efe33cdfd7b, 0x5a2c4a1a310be558,
//     0x69e43fcb628fbeb7, 0x99bd77ef54c90d36, 0xbab1c4f59f066e65,
//     0x797fd05581e14764, 0x75de5603975e3ea9, 0x11ef41165111c73c,
//     0xb7ddf0821a4031f5, 0x3eec9e62cf45d24c, 0xcda86289d51cd2c7,
//     0x127483edee743fae, 0x4c62baba754703cf, 0xcd8d463bb2e9583a,
//     0xaa38a80cc6c609f3, 0x5f97356ca50a5986, 0x220a1b6bc88caeb,
//     0x20420bdd061f48c4, 0xb0e0c20838c35c57, 0xeddd78004259c3d2,
//     0xb7b854be9806aa3b, 0xa2256b1fc3bd00fe, 0x3ea3e4597d23917d,
//     0xd952cb1a7656852e, 0x89e052b4e095f921, 0x4be913d1c4f79a82,
//     0x9d36a507aa427257, 0x69b7818b57dbbf8,  0x21102213d2cae2cd,
//     0x27ec5888afbdb47e, 0x4f16a4e8c63e27f9, 0x250a3857af744546,
//     0x3e97bbeec0fcabdd, 0x4b6c65f8ca7fd632, 0xa91fce0f23e1be61,
//     0x5050c5a688052206, 0x9e2e3f1a6b85328f, 0xe09ec18b956f5fea,
//     0x4000f41b1b5b25e7, 0x3fbea3faba569084, 0xe471347f40647f65,
//     0xda7abaa5f3caf2c8, 0x189201a4940001f9, 0x29e183e37d7da328,
//     0xd2ae28418f093e67, 0x8e5cb797039be80e, 0x41604277260a071d,
//     0x11edac1b01696b0e, 0x6e27fc4394cebee3, 0xeeffd1b2b382a2c0,
//     0x2443385d4c4e195,  0x2ee724f1ad94f68e, 0xa4491e380c5cf7b,
//     0xeb48a728aaf18d2e,
// };

uint64_t GEARv2[256] = {
    0xb088d3a9e840f559, 0x5652c7f739ed20d6, 0x45b28969898972ab,
    0x6b0a89d5b68ec777, 0x368f573e8b7a31b7, 0x1dc636dce936d94b,
    0x207a4c4e5554d5b6, 0xa474b34628239acb, 0x3b06a83e1ca3b912,
    0x90e78d6c2f02baf7, 0xe1c92df7150d9a8a, 0x8e95053a1086d3ad,
    0x5a2ef4f1b83a0722, 0xa50fac949f807fae, 0x0e7303eb80d8d681,
    0x99b07edc1570ad0f, 0x689d2fb555fd3076, 0x00005082119ea468,
    0xc4b08306a88fcc28, 0x3eb0678af6374afd, 0xf19f87ab86ad7436,
    0xf2129fbfbe6bc736, 0x481149575c98a4ed, 0x0000010695477bc5,
    0x1fba37801a9ceacc, 0x3bf06fd663a49b6d, 0x99687e9782e3874b,
    0x79a10673aa50d8e3, 0xe4accf9e6211f420, 0x2520e71f87579071,
    0x2bd5d3fd781a8a9b, 0x00de4dcddd11c873, 0xeaa9311c5a87392f,
    0xdb748eb617bc40ff, 0xaf579a8df620bf6f, 0x86a6e5da1b09c2b1,
    0xcc2fc30ac322a12e, 0x355e2afec1f74267, 0x2d99c8f4c021a47b,
    0xbade4b4a9404cfc3, 0xf7b518721d707d69, 0x3286b6587bf32c20,
    0x0000b68886af270c, 0xa115d6e4db8a9079, 0x484f7e9c97b2e199,
    0xccca7bb75713e301, 0xbf2584a62bb0f160, 0xade7e813625dbcc8,
    0x000070940d87955a, 0x8ae69108139e626f, 0xbd776ad72fde38a2,
    0xfb6b001fc2fcc0cf, 0xc7a474b8e67bc427, 0xbaf6f11610eb5d58,
    0x09cb1f5b6de770d1, 0xb0b219e6977d4c47, 0x00ccbc386ea7ad4a,
    0xcc849d0adf973f01, 0x73a3ef7d016af770, 0xc807d2d386bdbdfe,
    0x7f2ac9966c791730, 0xd037a86bc6c504da, 0xf3f17c661eaa609d,
    0xaca626b04daae687, 0x755a99374f4a5b07, 0x90837ee65b2caede,
    0x6ee8ad93fd560785, 0x0000d9e11053edd8, 0x9e063bb2d21cdbd7,
    0x07ab77f12a01d2b2, 0xec550255e6641b44, 0x78fb94a8449c14c6,
    0xc7510e1bc6c0f5f5, 0x0000320b36e4cae3, 0x827c33262c8b1a2d,
    0x14675f0b48ea4144, 0x267bd3a6498deceb, 0xf1916ff982f5035e,
    0x86221b7ff434fb88, 0x9dbecee7386f49d8, 0xea58f8cac80f8f4a,
    0x008d198692fc64d8, 0x6d38704fbabf9a36, 0xe032cb07d1e7be4c,
    0x228d21f6ad450890, 0x635cb1bfc02589a5, 0x4620a1739ca2ce71,
    0xa7e7dfe3aae5fb58, 0x0c10ca932b3c0deb, 0x2727fee884afed7b,
    0xa2df1c6df9e2ab1f, 0x4dcdd1ac0774f523, 0x000070ffad33e24e,
    0xa2ace87bc5977816, 0x9892275ab4286049, 0xc2861181ddf18959,
    0xbb9972a042483e19, 0xef70cd3766513078, 0x00000513abfc9864,
    0xc058b61858c94083, 0x09e850859725e0de, 0x9197fb3bf83e7d94,
    0x7e1e626d12b64bce, 0x520c54507f7b57d1, 0xbee1797174e22416,
    0x6fd9ac3222e95587, 0x0023957c9adfbf3e, 0xa01c7d7e234bbe15,
    0xaba2c758b8a38cbb, 0x0d1fa0ceec3e2b30, 0x0bb6a58b7e60b991,
    0x4333dd5b9fa26635, 0xc2fd3b7d4001c1a3, 0xfb41802454731127,
    0x65a56185a50d18cb, 0xf67a02bd8784b54f, 0x696f11dd67e65063,
    0x00002022fca814ab, 0x8cd6be912db9d852, 0x695189b6e9ae8a57,
    0xee9453b50ada0c28, 0xd8fc5ea91a78845e, 0xab86bf191a4aa767,
    0x0000c6b5c86415e5, 0x267310178e08a22e, 0xed2d101b078bca25,
    0x3b41ed84b226a8fb, 0x13e622120f28dc06, 0xa315f5ebfb706d26,
    0x8816c34e3301bace, 0xe9395b9cbb71fdae, 0x002ce9202e721648,
    0x4283db1d2bb3c91c, 0xd77d461ad2b1a6a5, 0xe2ec17e46eeb866b,
    0xb8e0be4039fbc47c, 0xdea160c4d5299d04, 0x7eec86c8d28c3634,
    0x2119ad129f98a399, 0xa6ccf46b61a283ef, 0x2c52cedef658c617,
    0x2db4871169acdd83, 0x0000f0d6f39ecbe9, 0x3dd5d8c98d2f9489,
    0x8a1872a22b01f584, 0xf282a4c40e7b3cf2, 0x8020ec2ccb1ba196,
    0x6693b6e09e59e313, 0x0000ce19cc7c83eb, 0x20cb5735f6479c3b,
    0x762ebf3759d75a5b, 0x207bfe823d693975, 0xd77dc112339cd9d5,
    0x9ba7834284627d03, 0x217dc513e95f51e9, 0xb27b1a29fc5e7816,
    0x00d5cd9831bb662d, 0x71e39b806d75734c, 0x7e572af006fb1a23,
    0xa2734f2f6ae91f85, 0xbf82c6b5022cddf2, 0x5c3beac60761a0de,
    0xcdc893bb47416998, 0x6d1085615c187e01, 0x77f8ae30ac277c5d,
    0x917c6b81122a2c91, 0x5b75b699add16967, 0x0000cf6ae79a069b,
    0xf3c40afa60de1104, 0x2063127aa59167c3, 0x621de62269d1894d,
    0xd188ac1de62b4726, 0x107036e2154b673c, 0x0000b85f28553a1d,
    0xf2ef4e4c18236f3d, 0xd9d6de6611b9f602, 0xa1fc7955fb47911c,
    0xeb85fd032f298dbd, 0xbe27502fb3befae1, 0xe3034251c4cd661e,
    0x441364d354071836, 0x0082b36c75f2983e, 0xb145910316fa66f0,
    0x021c069c9847caf7, 0x2910dfc75a4b5221, 0x735b353e1c57a8b5,
    0xce44312ce98ed96c, 0xbc942e4506bdfa65, 0xf05086a71257941b,
    0xfec3b215d351cead, 0x00ae1055e0144202, 0xf54b40846f42e454,
    0x00007fd9c8bcbcc8, 0xbfbd9ef317de9bfe, 0xa804302ff2854e12,
    0x39ce4957a5e5d8d4, 0xffb9e2a45637ba84, 0x55b9ad1d9ea0818b,
    0x00008acbf319178a, 0x48e2bfc8d0fbfb38, 0x8be39841e848b5e8,
    0x0e2712160696a08b, 0xd51096e84b44242a, 0x1101ba176792e13a,
    0xc22e770f4531689d, 0x1689eff272bbc56c, 0x00a92a197f5650ec,
    0xbc765990bda1784e, 0xc61441e392fcb8ae, 0x07e13a2ced31e4a0,
    0x92cbe984234e9d4d, 0x8f4ff572bb7d8ac5, 0x0b9670c00b963bd0,
    0x62955a581a03eb01, 0x645f83e5ea000254, 0x41fce516cd88f299,
    0xbbda9748da7a98cf, 0x0000aab2fe4845fa, 0x19761b069bf56555,
    0x8b8f5e8343b6ad56, 0x3e5d1cfd144821d9, 0xec5c1e2ca2b0cd8f,
    0xfaf7e0fea7fbb57f, 0x000000d3ba12961b, 0xda3f90178401b18e,
    0x70ff906de33a5feb, 0x0527d5a7c06970e7, 0x22d8e773607c13e9,
    0xc9ab70df643c3bac, 0xeda4c6dc8abe12e3, 0xecef1f410033e78a,
    0x0024c2b274ac72cb, 0x06740d954fa900b4, 0x1d7a299b323d6304,
    0xb3c37cb298cbead5, 0xc986e3c76178739b, 0x9fabea364b46f58a,
    0x6da214c5af85cc56, 0x17a43ed8b7a38f84, 0x6eccec511d9adbeb,
    0xf9cab30913335afb, 0x4a5e60c5f415eed2, 0x00006967503672b4,
    0x9da51d121454bb87, 0x84321e13b9bbc816, 0xfb3d6fb6ab2fdd8d,
    0x60305eed8e160a8d, 0xcbbf4b14e9946ce8, 0x00004f63381b10c3,
    0x07d5b7816fcc4e10, 0xe5a536726a6a8155, 0x57afb23447a07fdd,
    0x18f346f7abc9d394, 0x636dc655d61ad33d, 0xcc8bab4939f7f3f6,
    0x63c7a906c1dd187b,
};


#define SymbolCount 256
#define SeedLength 64
#define CacheSize 1024 * 1024 * 1024

#define ORIGIN_CDC 1
#define ROLLING_2Bytes 2
#define NORMALIZED_CDC 3
#define NORMALIZED_2Bytes 4

// Rolling2Bytes Mask
uint32_t FING_GEAR_08KB_ls = 0xd9300353 << 1;
uint32_t FING_GEAR_02KB_ls = 0xd9000353 << 1;
uint32_t FING_GEAR_32KB_ls = 0xd9f00353 << 1;

uint64_t LEARv2[256];

uint64_t FING_GEAR_08KB_ls_64 = 0x0000d93003530000 << 1;
uint64_t FING_GEAR_02KB_ls_64 = 0x0000d90003530000 << 1;
uint64_t FING_GEAR_32KB_ls_64 = 0x0000d9f003530000 << 1;
uint64_t FING_GEAR_08KB_64 = 0x0000d93003530000;

uint64_t FING_GEAR_02KB_64 = 0x0000d90003530000;
uint64_t FING_GEAR_32KB_64 = 0x0000d9f003530000;

// global variants
struct timeval tmStart, tmEnd;
struct chunk_info *users = NULL;

float totalTm = 0;
int chunk_dist[30];
uint32_t g_global_matrix[SymbolCount];
uint32_t g_global_matrix_left[SymbolCount];
uint32_t expectCS;
uint32_t Mask_15;
uint32_t Mask_11;
uint64_t Mask_11_64, Mask_15_64;

uint32_t MinSize = 8192 / 4;;
uint32_t MinSize_divide_by_2;
uint32_t MaxSize = 8192 * 4;
int sameCount = 0;
int tmpCount = 0;
int smalChkCnt = 0;  //记录小于8KB的分块

// init function
void fastCDC_init(void);

int (*chunking) (unsigned char*p, int n);

// origin fastcdc function
int cdc_origin_64(unsigned char *p, int n);

// fastcdc with once rolling 2 bytes 
int rolling_data_2byes_64(unsigned char *p, int n);

// normalized fastcdc
int normalized_chunking_64(unsigned char *p, int n);

// normalized fastcdc with once rolling 2 bytes
int normalized_chunking_2byes_64(unsigned char *p, int n);

// functions
void fastCDC_init(void) {
    unsigned char md5_digest[16];
    uint8_t seed[SeedLength];
    for (int i = 0; i < SymbolCount; i++) {

        for (int j = 0; j < SeedLength; j++) {
            seed[j] = i;
        }

        g_global_matrix[i] = 0;
        MD5(seed, SeedLength, md5_digest);
        memcpy(&(g_global_matrix[i]), md5_digest, 4);
        g_global_matrix_left[i] = g_global_matrix[i] << 1;
    }

    // 64 bit init
    for (int i = 0; i < SymbolCount; i++) {
        LEARv2[i] = GEARv2[i] << 1;
    }

    MinSize = 8192 / 4;
    MaxSize = 8192 * 4;    // 32768;
    Mask_15 = 0xf9070353;  //  15个1
    Mask_11 = 0xd9000353;  //  11个1
    Mask_11_64 = 0x0000d90003530000;
    Mask_15_64 = 0x0000f90703530000;
    MinSize_divide_by_2 = MinSize / 2;
}

int normalized_chunking_64(unsigned char *p, int n) {
    uint64_t fingerprint = 0, digest;
    MinSize = 6 * 1024;
    int i = MinSize, Mid = 8 * 1024;

    // the minimal subChunk Size.
    if (n <= MinSize)  
        return n;

    if (n > MaxSize)
        n = MaxSize;
    else if (n < Mid)
        Mid = n;

    while (i < Mid) {
        fingerprint = (fingerprint << 1) + (GEARv2[p[i]]);

        if ((!(fingerprint & FING_GEAR_32KB_64))) {
            return i;
        }

        i++;
    }

    while (i < n) {
        fingerprint = (fingerprint << 1) + (GEARv2[p[i]]);

        if ((!(fingerprint & FING_GEAR_02KB_64))) {
            return i;
        }

        i++;
    }

    return n;
}

int normalized_chunking_2byes_64(unsigned char *p, int n) {
    uint64_t fingerprint = 0, digest;
    MinSize = 6 * 1024;
    int i = MinSize / 2, Mid = 8 * 1024;

    // the minimal subChunk Size.
    if (n <= MinSize) 
        return n;

    if (n > MaxSize)
        n = MaxSize;
    else if (n < Mid)
        Mid = n;

    while (i < Mid / 2) {
        int a = i * 2;
        fingerprint = (fingerprint << 2) + (LEARv2[p[a]]);

        if ((!(fingerprint & FING_GEAR_32KB_ls_64))) {
            return a;
        }

        fingerprint += GEARv2 [p[a + 1]];  

        if ((!(fingerprint & FING_GEAR_32KB_64))) {
            return a + 1;
        }

        i++;
    }

    while (i < n / 2) {
        int a = i * 2;
        fingerprint = (fingerprint << 2) + (LEARv2[p[a]]);

        if ((!(fingerprint & FING_GEAR_02KB_ls_64))) {
            return a;
        }

        fingerprint += GEARv2[p[a + 1]];

        if ((!(fingerprint & FING_GEAR_02KB_64))) {
            return a + 1;
        }

        i++;
    }

    return n;
}

int rolling_data_2byes_64(unsigned char *p, int n) {
    uint64_t fingerprint = 0, digest;
    int i = MinSize_divide_by_2;

    // the minimal subChunk Size.
    if (n <= MinSize) 
        return n;

    if (n > MaxSize) n = MaxSize;

    while (i < n / 2) {
        int a = i * 2;
        fingerprint = (fingerprint << 2) + (LEARv2[p[a]]);

        if ((!(fingerprint & FING_GEAR_08KB_ls_64))) {
            return a;
        }

        fingerprint += GEARv2[p[a + 1]];

        if ((!(fingerprint & FING_GEAR_08KB_64))) {
            return a + 1;
        }

        i++;
    }

    return n;
}

int cdc_origin_64(unsigned char *p, int n) {
    uint64_t fingerprint = 0, digest;
    int i = MinSize;
    // return n;
    // the minimal subChunk Size.
    if (n <= MinSize)  
        return n;

    if (n > MaxSize) n = MaxSize;

    while (i < n) {
        fingerprint = (fingerprint << 1) + (GEARv2[p[i]]);
        if ((!(fingerprint & FING_GEAR_08KB_64))) {
            return i;
        }
        i++;
    }

    return n;
}

