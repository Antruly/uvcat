
/*!40101 SET @OLD_CHARACTER_SET_CLIENT=@@CHARACTER_SET_CLIENT */;
/*!40101 SET @OLD_CHARACTER_SET_RESULTS=@@CHARACTER_SET_RESULTS */;
/*!40101 SET @OLD_COLLATION_CONNECTION=@@COLLATION_CONNECTION */;
/*!50503 SET NAMES utf8mb4 */;
/*!40103 SET @OLD_TIME_ZONE=@@TIME_ZONE */;
/*!40103 SET TIME_ZONE='+00:00' */;
/*!40014 SET @OLD_UNIQUE_CHECKS=@@UNIQUE_CHECKS, UNIQUE_CHECKS=0 */;
/*!40014 SET @OLD_FOREIGN_KEY_CHECKS=@@FOREIGN_KEY_CHECKS, FOREIGN_KEY_CHECKS=0 */;
/*!40101 SET @OLD_SQL_MODE=@@SQL_MODE, SQL_MODE='NO_AUTO_VALUE_ON_ZERO' */;
/*!40111 SET @OLD_SQL_NOTES=@@SQL_NOTES, SQL_NOTES=0 */;

CREATE DATABASE /*!32312 IF NOT EXISTS*/ `nb3_encodings` /*!40100 DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_0900_ai_ci */ /*!80016 DEFAULT ENCRYPTION='N' */;

USE `nb3_encodings`;
DROP TABLE IF EXISTS `enc_binary`;
/*!40101 SET @saved_cs_client     = @@character_set_client */;
/*!50503 SET character_set_client = utf8mb4 */;
CREATE TABLE `enc_binary` (
  `id` int NOT NULL,
  `v` varbinary(200) DEFAULT NULL,
  PRIMARY KEY (`id`) USING BTREE
) ENGINE=InnoDB DEFAULT CHARSET=binary ROW_FORMAT=DYNAMIC;
/*!40101 SET character_set_client = @saved_cs_client */;

LOCK TABLES `enc_binary` WRITE;
/*!40000 ALTER TABLE `enc_binary` DISABLE KEYS */;
INSERT INTO `enc_binary` VALUES (1,_binary '\0�');
/*!40000 ALTER TABLE `enc_binary` ENABLE KEYS */;
UNLOCK TABLES;
DROP TABLE IF EXISTS `enc_latin1`;
/*!40101 SET @saved_cs_client     = @@character_set_client */;
/*!50503 SET character_set_client = utf8mb4 */;
CREATE TABLE `enc_latin1` (
  `id` int NOT NULL,
  `v` varchar(200) CHARACTER SET latin1 COLLATE latin1_swedish_ci DEFAULT NULL,
  PRIMARY KEY (`id`) USING BTREE
) ENGINE=InnoDB DEFAULT CHARSET=latin1 ROW_FORMAT=DYNAMIC;
/*!40101 SET character_set_client = @saved_cs_client */;

LOCK TABLES `enc_latin1` WRITE;
/*!40000 ALTER TABLE `enc_latin1` DISABLE KEYS */;
INSERT INTO `enc_latin1` VALUES (1,'Café ñ ü ß');
/*!40000 ALTER TABLE `enc_latin1` ENABLE KEYS */;
UNLOCK TABLES;
DROP TABLE IF EXISTS `enc_utf8mb3`;
/*!40101 SET @saved_cs_client     = @@character_set_client */;
/*!50503 SET character_set_client = utf8mb4 */;
CREATE TABLE `enc_utf8mb3` (
  `id` int NOT NULL,
  `v` varchar(200) CHARACTER SET utf8mb3 COLLATE utf8mb3_general_ci DEFAULT NULL,
  PRIMARY KEY (`id`) USING BTREE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 ROW_FORMAT=DYNAMIC;
/*!40101 SET character_set_client = @saved_cs_client */;

LOCK TABLES `enc_utf8mb3` WRITE;
/*!40000 ALTER TABLE `enc_utf8mb3` DISABLE KEYS */;
INSERT INTO `enc_utf8mb3` VALUES (1,'UTF8mb3 中文');
/*!40000 ALTER TABLE `enc_utf8mb3` ENABLE KEYS */;
UNLOCK TABLES;
DROP TABLE IF EXISTS `enc_utf8mb4`;
/*!40101 SET @saved_cs_client     = @@character_set_client */;
/*!50503 SET character_set_client = utf8mb4 */;
CREATE TABLE `enc_utf8mb4` (
  `id` int NOT NULL,
  `v` varchar(200) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci DEFAULT NULL,
  PRIMARY KEY (`id`) USING BTREE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci ROW_FORMAT=DYNAMIC;
/*!40101 SET character_set_client = @saved_cs_client */;

LOCK TABLES `enc_utf8mb4` WRITE;
/*!40000 ALTER TABLE `enc_utf8mb4` DISABLE KEYS */;
INSERT INTO `enc_utf8mb4` VALUES (1,'中文简体'),(2,'繁體中文'),(3,'日本語'),(4,'한국어'),(5,'العربية'),(6,'עברית'),(7,'Русский'),(8,'Ελληνικά'),(9,'ไทย'),(10,'हिन्दी'),(11,'emoji 😀🎉🚀'),(12,'组合 ñ é ü ß');
/*!40000 ALTER TABLE `enc_utf8mb4` ENABLE KEYS */;
UNLOCK TABLES;
/*!40103 SET TIME_ZONE=@OLD_TIME_ZONE */;

/*!40101 SET SQL_MODE=@OLD_SQL_MODE */;
/*!40014 SET FOREIGN_KEY_CHECKS=@OLD_FOREIGN_KEY_CHECKS */;
/*!40014 SET UNIQUE_CHECKS=@OLD_UNIQUE_CHECKS */;
/*!40101 SET CHARACTER_SET_CLIENT=@OLD_CHARACTER_SET_CLIENT */;
/*!40101 SET CHARACTER_SET_RESULTS=@OLD_CHARACTER_SET_RESULTS */;
/*!40101 SET COLLATION_CONNECTION=@OLD_COLLATION_CONNECTION */;
/*!40111 SET SQL_NOTES=@OLD_SQL_NOTES */;

